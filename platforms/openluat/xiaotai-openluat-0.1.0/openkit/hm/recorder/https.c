/* SPDX-License-Identifier: MIT
 * Private, synchronous TLS connection for the recorder only. Keep both the CA
 * and the connection in the recorder worker. The normal device HTTP client
 * and its ownership rules are unchanged. */
#include <stdint.h>
#ifndef MBEDTLS_CONFIG_FILE
#define MBEDTLS_CONFIG_FILE "configs/config_ec_ssl_opencpu.h"
#endif
#include "mbedtls/sha256.h"
#include "mbedtls/ssl.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/platform_util.h"
#include "liot_os.h"
#include "liot_rtc.h"
#include "internal.h"
#include "transport.h"
#include "trust.h"
#include <stdio.h>
#include <string.h>

typedef struct {
    const demo_binding_service_context_t *identity;
    mbedtls_ssl_context ssl;
    uint32_t start, timeout;
    unsigned char buffer[2048];
    size_t pos, size;
} stream_t;

/* This SDK can disable date checks globally for other clients. Enforce the
 * validity interval for every certificate here, without changing those
 * globals or clearing any of the library's verification errors. */
static uint64_t calendar_key(const mbedtls_x509_time *t)
{
    return (((((uint64_t)t->year * 13U + t->mon) * 32U + t->day) * 24U +
                 t->hour) * 60U + t->min) * 60U + t->sec;
}

static int verify_dates(void *context, mbedtls_x509_crt *cert, int depth, uint32_t *flags)
{
    (void)depth;
    uint64_t now = *(const uint64_t *)context;
    if (now < calendar_key(&cert->valid_from)) *flags |= MBEDTLS_X509_BADCERT_FUTURE;
    if (now > calendar_key(&cert->valid_to)) *flags |= MBEDTLS_X509_BADCERT_EXPIRED;
    return 0;
}

static bool live(const stream_t *s)
{
    return (uint32_t)(liot_rtos_get_running_time() - s->start) < s->timeout &&
           !rec_cancelled() && demo_binding_service_context_current(s->identity);
}

static bool retryable(int rc)
{
    return rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE;
}

/* Only after sending a complete file. The server can spend up to 25 s
 * verifying audio and 45 s storing it before it returns a receipt. Keep
 * connection setup and small requests on the normal timeout. */
static int receipt_recv(void *ctx, unsigned char *buf, size_t len, uint32_t timeout)
{
    (void)timeout;
    for (unsigned i=0; i<16U && !rec_cancelled(); ++i) {
        int rc=mbedtls_net_recv_timeout(ctx,buf,len,5000U);
        if (rc!=MBEDTLS_ERR_SSL_TIMEOUT) return rc;
    }
    return MBEDTLS_ERR_SSL_TIMEOUT;
}

static int receive_tls(stream_t *s)
{
    while (live(s)) {
        int rc = mbedtls_ssl_read(&s->ssl, s->buffer, sizeof(s->buffer));
        if (!retryable(rc)) return rc;
        liot_rtos_task_sleep_ms(5);
    }
    return -1;
}
#include "receive.inc"

static bool send_all(stream_t *s, const unsigned char *data, size_t n,
                     const rec_body_t *body, size_t base)
{
    size_t sent=0;
    while (sent<n && live(s)) {
        size_t step = n-sent > 4096U ? 4096U : n-sent;
        int rc = mbedtls_ssl_write(&s->ssl, data+sent, step);
        if (retryable(rc)) {
            liot_rtos_task_sleep_ms(5);
            continue;
        }
        if (rc <= 0 || (size_t)rc > step) return false;
        sent += (size_t)rc;
        if (body && body->progress)
            body->progress((uint32_t)(base+sent),(uint32_t)body->file_size);
    }
    return sent == n;
}

/* One HTTP request and one file part for the entire recording. A short
 * source never sends a closing boundary and cannot produce a valid receipt. */
static bool send_body(stream_t *s, const rec_body_t *body)
{
    if (!send_all(s,body->head,body->head_size,NULL,0)) return false;
    size_t offset=0;
    while (offset<body->file_size && live(s)) {
        const uint8_t *part=NULL;
        size_t n=0;
        if (!body->next(body->source,&part,&n) || !part || !n || n>body->file_size-offset ||
            !send_all(s,part,n,body,offset)) return false;
        offset+=n;
    }
    return offset==body->file_size && send_all(s,body->tail,body->tail_size,NULL,0);
}

/* The OpenKit F9D_D library uses the OpenCPU mbedTLS layout. A mismatch
 * must fail compilation instead of overwriting another worker variable. */
_Static_assert(sizeof(mbedtls_ssl_context) == 200 && offsetof(mbedtls_ssl_context, sni) == 196 &&
               sizeof(mbedtls_ssl_config) == 164 &&
               sizeof(mbedtls_entropy_context) == 280 && sizeof(mbedtls_ctr_drbg_context) == 328 &&
               sizeof(mbedtls_x509_crt) == 340 && sizeof(mbedtls_net_context) == 4,
               "Verify OpenKit mbedTLS ABI for this base package");

int rec_exchange(const demo_binding_service_context_t *identity, const char *path,
                 const char *token, uint8_t cid, const rec_body_t *body,
                 char *response, int *status)
{
    /* This one fixed JSON request never borrows an audio reader. */
    static const char formats[] =
        "{\"pipelines\":[\"audio_asr_llm\"],\"audio_formats\":[{\"codec\":\"opus\","
        "\"container\":\"ogg\",\"sample_rate_hz\":16000,\"channels\":1}]}";
    const bool negotiate=!body && !strcmp(path,REC_NEGOTIATE_PATH);
    stream_t s={0};
    mbedtls_ssl_config cfg;
    mbedtls_x509_crt ca;
    mbedtls_net_context net;
    mbedtls_ctr_drbg_context rng;
    mbedtls_entropy_context entropy;
    char headers[1792];
    int result=-1, rc=0;
    uint64_t now=0;
    s.identity=identity;
    s.start=liot_rtos_get_running_time();
    /* Allow slow 4G transfer without keeping a stalled connection forever. */
    s.timeout=body ? 120000U+(uint32_t)(body->file_size/8U) : 30000U;
    mbedtls_net_init(&net);
    mbedtls_ssl_init(&s.ssl);
    mbedtls_ssl_config_init(&cfg);
    mbedtls_x509_crt_init(&ca);
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&rng);

    do {
        /* Mix device-specific material into the SDK entropy source. */
        uint8_t extra[32];
        rc=mbedtls_sha256_ret((const unsigned char *)token,strlen(token),extra,0);
        if (!rc) rc=mbedtls_ctr_drbg_seed(&rng,mbedtls_entropy_func,&entropy,extra,sizeof(extra));
        mbedtls_platform_zeroize(extra,sizeof(extra));
        if (rc || !live(&s)) break;
        rc=mbedtls_x509_crt_parse(&ca,(const unsigned char *)recorder_root_pem,
                                  sizeof(recorder_root_pem));
        if (rc) break;
        rc=mbedtls_ssl_config_defaults(&cfg,MBEDTLS_SSL_IS_CLIENT,
                                       MBEDTLS_SSL_TRANSPORT_STREAM,MBEDTLS_SSL_PRESET_DEFAULT);
        if (rc) break;
        mbedtls_ssl_conf_min_version(&cfg,MBEDTLS_SSL_MAJOR_VERSION_3,MBEDTLS_SSL_MINOR_VERSION_3);
        mbedtls_ssl_conf_authmode(&cfg,MBEDTLS_SSL_VERIFY_REQUIRED);
        mbedtls_ssl_conf_ca_chain(&cfg,&ca,NULL);
        liot_rtc_time_s rtc;
        if (liot_rtc_get_time(&rtc)!=LIOT_RTC_SUCCESS) break;
        const mbedtls_x509_time utc = {rtc.tm_year,rtc.tm_mon,rtc.tm_mday,
                                       rtc.tm_hour,rtc.tm_min,rtc.tm_sec};
        now=calendar_key(&utc);
        mbedtls_ssl_conf_verify(&cfg,verify_dates,&now);
        mbedtls_ssl_conf_rng(&cfg,mbedtls_ctr_drbg_random,&rng);
        mbedtls_ssl_conf_read_timeout(&cfg,15000U);
        rc=mbedtls_ssl_setup(&s.ssl,&cfg);
        if (rc) break;
        /* EC's fork requires explicit SNI in addition to setting the expected
         * peer name. Without it the gateway presents its default certificate. */
        s.ssl.sni=1;
        rc=mbedtls_ssl_set_hostname(&s.ssl,REC_HOST);
        if (rc || !live(&s)) break;
        rc=mbedtls_net_connect(&net,REC_HOST,"443",MBEDTLS_NET_PROTO_TCP,cid);
        if (rc || !live(&s)) break;
        mbedtls_ssl_set_bio(&s.ssl,&net,mbedtls_net_send,mbedtls_net_recv,mbedtls_net_recv_timeout);
        do {
            rc=mbedtls_ssl_handshake(&s.ssl);
            if (!retryable(rc)) break;
            liot_rtos_task_sleep_ms(5);
        } while (live(&s));
        if (rc || mbedtls_ssl_get_verify_result(&s.ssl)!=0 || !live(&s)) break;
        int n=snprintf(headers,sizeof(headers),
            "%s %s HTTP/1.1\r\nHost: " REC_HOST "\r\nAuthorization: Bearer %s\r\n"
            "Accept: application/json\r\nAccept-Encoding: identity\r\nConnection: close\r\n",
            (body || negotiate) ? "POST" : "GET",path,token);
        if (n<=0 || (size_t)n>=sizeof(headers)) break;
        if (body || negotiate) {
            int len=snprintf(headers+n,sizeof(headers)-n,
                   "Content-Type: %s\r\nContent-Length: %lu\r\n",
                   negotiate ? "application/json" : "multipart/form-data; boundary=" REC_BOUNDARY,
                   (unsigned long)(negotiate ? sizeof(formats)-1U : body->size));
            if (len<=0 || (size_t)len>=sizeof(headers)-n) break;
            n+=len;
        }
        if ((size_t)n+2>sizeof(headers)) break;
        memcpy(headers+n,"\r\n",2);
        if (!send_all(&s,(unsigned char *)headers,(size_t)n+2,NULL,0)) break;
        if (negotiate && !send_all(&s,(const uint8_t *)formats,sizeof(formats)-1U,NULL,0)) break;
        if (body && !send_body(&s,body)) break;
        if (body) mbedtls_ssl_set_bio(&s.ssl,&net,mbedtls_net_send,mbedtls_net_recv,receipt_recv);
        if (!read_reply(&s,response,status) || !live(&s)) break;
        result=0;
        (void)mbedtls_ssl_close_notify(&s.ssl);
    } while (0);
    if (result) response[0]=0;
    mbedtls_platform_zeroize(headers,sizeof(headers));
    mbedtls_net_free(&net);
    mbedtls_ssl_free(&s.ssl);
    mbedtls_ssl_config_free(&cfg);
    mbedtls_ctr_drbg_free(&rng);
    mbedtls_entropy_free(&entropy);
    mbedtls_x509_crt_free(&ca);
    mbedtls_platform_zeroize(&s,sizeof(s));
    return result;
}
