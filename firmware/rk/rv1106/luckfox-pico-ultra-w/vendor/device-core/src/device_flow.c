/** \file device_flow.c
 * \brief Device provisioning — HTTP + MQTT + OpenSSL signing.
 *
 * Linux reference: demonstrates how a device communicates with the server
 * using Linux/POSIX libraries.
 *
 * Libraries used:
 *   - libcurl       (HTTP GET/POST, TLS)
 *   - libmosquitto  (MQTT 3.1.1 client, TLS)
 *   - OpenSSL       (HMAC-SHA256, Base64)
 *   - pthread       (heartbeat thread, temp-mqtt wait)
 */

#include "device_flow.h"

#include <assert.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <strings.h>

#include <curl/curl.h>
#include <mosquitto.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>

#include <cjson/cJSON.h>

#include "common.h"
#include "device_adapter.h"
#include "device_observer.h"
#include "http_tls.h"
#include "media_format.h"

#ifndef DEVICE_SIM_CHIP_MODEL
#define DEVICE_SIM_CHIP_MODEL "unknown"
#endif
#ifndef DEVICE_SIM_BOARD_MODEL
#define DEVICE_SIM_BOARD_MODEL "thingconnect-device-sim-c"
#endif
#ifndef DEVICE_SIM_FIRMWARE_VERSION
#error "Build with the board product version"
#endif
#if !defined(DEVICE_SIM_BUILD_NUMBER) || DEVICE_SIM_BUILD_NUMBER < 1
#error "Build number must be a positive integer"
#endif

/* ── Global stop flag (shared across modules, defined in main.c) ──── */
extern volatile sig_atomic_t g_stop;
static atomic_int s_auth_restart;
void device_auth_request_restart(void) {
    atomic_store(&s_auth_restart, 1);
    g_stop = 1;
}
int device_auth_restart_requested(void) {
    return atomic_load(&s_auth_restart);
}
void device_auth_reset_restart(void) { atomic_store(&s_auth_restart, 0); }

static pthread_once_t s_mqtt_initialize = PTHREAD_ONCE_INIT;
static int s_mqtt_initialize_result = -1;
static void _mqtt_cleanup(void) { (void)mosquitto_lib_cleanup(); }
static void _mqtt_initialize(void) {
    s_mqtt_initialize_result = mosquitto_lib_init();
    if (!s_mqtt_initialize_result) atexit(_mqtt_cleanup);
}
static int _mqtt_ready(void) {
    return pthread_once(&s_mqtt_initialize, _mqtt_initialize) ? -1 : s_mqtt_initialize_result;
}
int device_binding_retry(int retry_after_seconds) {
    int delay=device_protocol_binding_backoff(retry_after_seconds);
    LOG_W("绑定尚未完成；%d 秒后由 supervisor 重试，期间不刷新验证码",delay);
    struct timespec start,now;
    clock_gettime(CLOCK_MONOTONIC,&start);
    do {
        if(g_stop) return 0;
        sleep_ms(100);
        clock_gettime(CLOCK_MONOTONIC,&now);
    } while(now.tv_sec-start.tv_sec<delay);
    return DEVICE_RESTART_TEMPORARY;
}

/* ── CA certificate path (set by main) ─────────────────────────────── */
static char g_ca_cert[512] = "../assets/ca-certificates.crt";
static int g_mqtt_insecure;

void set_mqtt_ca_cert(const char *path) {
    if (path && path[0]) {
        STR_COPY(g_ca_cert, path);
    }
}

void set_mqtt_insecure(int insecure) {
    g_mqtt_insecure = insecure ? 1 : 0;
}

/* Configure broker TLS once and fail fast on a missing/unreadable CA bundle.
 * Continuing without this check leaves a TLS broker unreachable while the UI
 * only reports the device as offline. */
static int _configure_mqtt_tls(struct mosquitto *mq, int use_tls) {
    if (!use_tls) return 0;
    if (access(g_ca_cert, R_OK) != 0) {
        LOG_E("MQTT CA 证书不可读: %s (%s)", g_ca_cert, strerror(errno));
        device_recovery_report(DEVICE_RECOVERY_SECURITY, errno,
                               "MQTT CA 证书不可读");
        return -1;
    }
    int rc = mosquitto_tls_set(mq, g_ca_cert, NULL, NULL, NULL, NULL);
    if (rc != MOSQ_ERR_SUCCESS) {
        LOG_E("mosquitto_tls_set 失败: %s (cert=%s)", mosquitto_strerror(rc), g_ca_cert);
        device_recovery_report(DEVICE_RECOVERY_SECURITY, rc,
                               "MQTT TLS 配置失败");
        return -1;
    }
    if (g_mqtt_insecure) {
        rc = mosquitto_tls_insecure_set(mq, true);
        if (rc != MOSQ_ERR_SUCCESS) {
            LOG_E("mosquitto_tls_insecure_set 失败: %s", mosquitto_strerror(rc));
            return -1;
        }
    }
    return 0;
}

/* =========================================================================
 *  HTTP helpers (libcurl)
 * ========================================================================= */

/** Write callback: append received data to a StrBuf. */
static size_t _write_cb(void *ptr, size_t size, size_t nmemb, void *user) {
    StrBuf *sb = (StrBuf *)user;
    size_t total = size * nmemb;
    if (sb->len + total >= sb->cap) {
        LOG_E("HTTP 响应过大 (%zu + %zu >= %zu)", sb->len, total, sb->cap);
        return 0;  /* signal error to libcurl */
    }
    memcpy(sb->buf + sb->len, ptr, total);
    sb->len += total;
    sb->buf[sb->len] = '\0';
    return total;
}

static int _http_cancel(void *unused, curl_off_t dt, curl_off_t dn,
                        curl_off_t ut, curl_off_t un) {
    (void)unused; (void)dt; (void)dn; (void)ut; (void)un;
    return g_stop != 0;
}

/** Perform a synchronous HTTP GET, store body in `body`. */
static int http_get(const char *url, StrBuf *body, long *http_code) {
    CURL *curl = curl_easy_init();
    if (!curl) return -1;

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, _http_cancel);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, _write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, body);
    http_tls_apply(curl);

    CURLcode res = curl_easy_perform(curl);
    if (res != CURLE_OK) {
        LOG_E("HTTP GET %s 失败: %s", url, curl_easy_strerror(res));
        device_recovery_report(DEVICE_RECOVERY_NETWORK, (int)res,
                               "HTTP GET 失败");
        curl_easy_cleanup(curl);
        return -1;
    }
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, http_code);
    curl_easy_cleanup(curl);
    return 0;
}

/** Perform a synchronous HTTP POST with JSON body and optional headers.
 *  response body stored in `body`. */
static size_t _retry_after_cb(char *data,size_t size,size_t count,void *user) {
    size_t length=size*count;
    if(length>12 && length<128 && !strncasecmp(data,"Retry-After:",12)) {
        char value[128]; memcpy(value,data+12,length-12); value[length-12]=0;
        char *end=NULL; errno=0; long seconds=strtol(value,&end,10);
        if(end!=value && !errno && seconds>0 && seconds<=3600) {
            while(*end==' '||*end=='\t'||*end=='\r'||*end=='\n') ++end;
            if(!*end) *(int *)user=(int)seconds;
        }
    }
    return length;
}
static int http_post_ex(const char *url, const char *json_body,
                     const char **headers, int nheaders,
                     StrBuf *body, long *http_code,int *retry_after) {
    CURL *curl = curl_easy_init();
    if (!curl) return -1;

    struct curl_slist *hlist = NULL;
    if (headers) {
        for (int i = 0; i < nheaders; i++)
            hlist = curl_slist_append(hlist, headers[i]);
    }
    hlist = curl_slist_append(hlist, "Content-Type: application/json");

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, _http_cancel);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, json_body);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hlist);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, _write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, body);
    if(retry_after) {
        *retry_after=0;
        curl_easy_setopt(curl,CURLOPT_HEADERFUNCTION,_retry_after_cb);
        curl_easy_setopt(curl,CURLOPT_HEADERDATA,retry_after);
    }
    http_tls_apply(curl);

    CURLcode res = curl_easy_perform(curl);
    curl_slist_free_all(hlist);
    if (res != CURLE_OK) {
        LOG_E("HTTP POST %s 失败: %s", url, curl_easy_strerror(res));
        device_recovery_report(DEVICE_RECOVERY_NETWORK, (int)res,
                               "HTTP POST 失败");
        curl_easy_cleanup(curl);
        return -1;
    }
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, http_code);
    curl_easy_cleanup(curl);
    return 0;
}
static int http_post(const char *url,const char *json_body,const char **headers,
                     int nheaders,StrBuf *body,long *http_code) {
    return http_post_ex(url,json_body,headers,nheaders,body,http_code,NULL);
}

/** Helper: extract code field from JSON response, return as int.
 *  Returns -1 if not found. */
static int json_code(const char *json_str) {
    cJSON *root = cJSON_Parse(json_str);
    if (!root) return -1;
    cJSON *code = cJSON_GetObjectItem(root, "code");
    int val = code && cJSON_IsNumber(code) ? code->valueint : -1;
    cJSON_Delete(root);
    return val;
}

/** Helper: extract a string field from the root JSON object. */
static int json_root_str(const char *json_str, const char *key,
                         char *out, size_t out_size) {
    cJSON *root = cJSON_Parse(json_str);
    if (!root) return -1;
    cJSON *item = cJSON_GetObjectItem(root, key);
    int ret = -1;
    if (item && cJSON_IsString(item) && item->valuestring[0] != '\0') {
        str_copy(out, out_size, item->valuestring);
        ret = 0;
    }
    cJSON_Delete(root);
    return ret;
}

/** Helper: extract data object from JSON response, return as string.
 *  Writes into out buffer. Returns 0 on success, -1 on error. */
static int json_data_str(const char *json_str, const char *key,
                         char *out, size_t out_size) {
    cJSON *root = device_protocol_parse(json_str,strlen(json_str));
    if (!root) return -1;
    cJSON *data = cJSON_GetObjectItem(root, "data");
    int ret = -1;
    if (data) {
        cJSON *item = cJSON_GetObjectItem(data, key);
        if (item && cJSON_IsString(item) && item->valuestring[0] &&
            strlen(item->valuestring)<out_size) {
            str_copy(out, out_size, item->valuestring);
            ret = 0;
        }
    }
    cJSON_Delete(root);
    return ret;
}

/* =========================================================================
 *  Crypto: HMAC-SHA256 + Base64 (OpenSSL libcrypto)
 * ========================================================================= */

int hmac_sha256_b64(const char *key, const char *data,
                    char *out, size_t out_size) {
    if (!key || !data || !out || out_size < 45U || strlen(key) > INT_MAX) {
        LOG_E("HMAC-SHA256 签名参数无效");
        return -1;
    }
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int digest_len = 0;
    if (!HMAC(EVP_sha256(), key, (int)strlen(key),
              (const unsigned char *)data, strlen(data),
              digest, &digest_len) || digest_len != 32U) {
        LOG_E("HMAC-SHA256 签名失败");
        OPENSSL_cleanse(digest, sizeof(digest));
        return -1;
    }

    int encoded_len = EVP_EncodeBlock((unsigned char *)out, digest,
                                      (int)digest_len);
    OPENSSL_cleanse(digest, sizeof(digest));
    if (encoded_len != 44 || (size_t)encoded_len >= out_size) {
        LOG_E("Base64 编码失败");
        return -1;
    }
    out[encoded_len] = '\0';
    return 0;
}

/* =========================================================================
 *  Service discovery
 * ========================================================================= */

int device_services_parse_json(DeviceServices *svc, const char *json) {
    if (!svc || !json) return -1;
    memset(svc, 0, sizeof(*svc));
    cJSON *root = cJSON_ParseWithOpts(json, NULL, 1);
    if (!root || !cJSON_IsObject(root)) {
        LOG_E("服务发现响应非有效 JSON 对象");
        cJSON_Delete(root);
        return -1;
    }

    const char *fields[] = {
        "device-srv", "voip-srv", "ai-srv", "call-srv",
        "mqtt-srv", "tirtc-srv"
    };
    for (int i = 0; i < 6; i++) {
        cJSON *item = cJSON_GetObjectItemCaseSensitive(root, fields[i]);
        if (!cJSON_IsString(item) || !item->valuestring[0]) {
            LOG_E("服务发现缺失字段: %s", fields[i]);
            cJSON_Delete(root);
            return -1;
        }
        const char *val = item->valuestring;
        char *destination = NULL;
        size_t capacity = 0;
        if (i == 0) {
            destination = svc->device_server;
            capacity = sizeof(svc->device_server);
        } else if (i == 1) {
            destination = svc->voip_server;
            capacity = sizeof(svc->voip_server);
        } else if (i == 2) {
            destination = svc->ai_server;
            capacity = sizeof(svc->ai_server);
        } else if (i == 3) {
            destination = svc->call_server;
            capacity = sizeof(svc->call_server);
        } else if (i == 5) {
            destination = svc->tirtc_endpoint;
            capacity = sizeof(svc->tirtc_endpoint);
        }
        if (destination) {
            if (strlen(val) >= capacity) {
                LOG_E("服务发现字段过长: %s", fields[i]);
                cJSON_Delete(root);
                return -1;
            }
            str_copy(destination, capacity, val);
        }
        if (i == 4) {
            const char *hp = val;
            int is_tls = 0;
            if (strncmp(hp, "mqtts://", 8) == 0) {
                hp += 8;
                is_tls = 1;
            } else if (strncmp(hp, "mqtt://", 7) == 0) {
                hp += 7;
            } else {
                LOG_E("mqtt-srv scheme 异常: %s", val);
                cJSON_Delete(root);
                return -1;
            }
            const char *colon = strrchr(hp, ':');
            if (!colon || colon == hp) {
                LOG_E("mqtt-srv 格式异常: %s", val);
                cJSON_Delete(root);
                return -1;
            }
            size_t host_len = (size_t)(colon - hp);
            if (host_len >= sizeof(svc->mqtt_host)) {
                LOG_E("mqtt-srv 主机名过长");
                cJSON_Delete(root);
                return -1;
            }
            memcpy(svc->mqtt_host, hp, host_len);
            svc->mqtt_host[host_len] = '\0';
            errno = 0;
            char *port_end = NULL;
            long parsed_port = strtol(colon + 1, &port_end, 10);
            if (errno != 0 || port_end == colon + 1 || *port_end != '\0' ||
                parsed_port < 1 || parsed_port > 65535) {
                LOG_E("mqtt-srv 端口异常: %s", val);
                cJSON_Delete(root);
                return -1;
            }
            svc->mqtt_port = (int)parsed_port;
            svc->mqtt_tls = is_tls;
        }
    }

    /* This optional service must never prevent the original RTC services from
     * starting. Discovery may advertise HTTP; upgrade this same authority to
     * HTTPS before any recognition credentials or audio can be transmitted. */
    const cJSON *recognition=cJSON_GetObjectItemCaseSensitive(root,"recognition-srv");
    if(cJSON_IsString(recognition) && recognition->valuestring[0]) {
        const char *address=recognition->valuestring;
        int plain=!strncmp(address,"http://",7),secure=!strncmp(address,"https://",8);
        const char *authority=address+(plain?7:secure?8:0);
        int valid=(plain||secure) && authority[0] && authority[0]!='/';
        for(const unsigned char *p=(const unsigned char *)address;valid && *p;++p)
            if(*p<=32 || *p>=127 || *p=='@' || *p=='#' || *p=='?' || *p=='\\') valid=0;
        if(valid && strlen(address)+(unsigned)plain<sizeof(svc->recognition_server))
            snprintf(svc->recognition_server,sizeof(svc->recognition_server),"https://%s",authority);
        else LOG_W("识别服务地址无效，原有RTC服务继续运行");
    } else if(recognition && !cJSON_IsNull(recognition))
        LOG_W("识别服务未配置有效地址，原有RTC服务继续运行");
    cJSON_Delete(root);
    return 0;
}

int fetch_services(DeviceServices *svc, const char *base_url) {
    if (!svc) return -1;
    memset(svc, 0, sizeof(*svc));
    char url[512];
    if (base_url && base_url[0]) {
        size_t base_length = strlen(base_url);
        int written = snprintf(
            url, sizeof(url), "%s%sservices", base_url,
            base_url[base_length - 1] == '/' ? "" : "/");
        if (written < 0 || (size_t)written >= sizeof(url)) {
            LOG_E("服务发现入口地址过长");
            return -1;
        }
    } else {
        snprintf(url, sizeof(url), "https://ep-open.tangeopen.com/services");
    }
    LOG_D("fetch_services  GET %s", url);

    char body_buf[4096];
    StrBuf body;
    sb_init(&body, body_buf, sizeof(body_buf));

    long http_code = 0;
    if (http_get(url, &body, &http_code) != 0 || http_code != 200) {
        LOG_E("服务发现失败 HTTP %ld", http_code);
        return -1;
    }

    if (device_services_parse_json(svc, body.buf) != 0)
        return -1;

    LOG_I("服务发现完成: device=%s mqtt=%s:%d tirtc=%s",
          svc->device_server, svc->mqtt_host, svc->mqtt_port,
          svc->tirtc_endpoint);
    return 0;
}

/* =========================================================================
 *  Device report
 * ========================================================================= */

int report_device(const char *server,
                  const char *mac, const char *device_id,
                  const char *device_key,
                  ReportResult *result) {
    if(!result) return -1;
    memset(result,0,sizeof(*result));
    char url[512];
    snprintf(url, sizeof(url), "%s/v1/device/report", server);

    char payload[512];
    cJSON *root = cJSON_CreateObject();
    if (!root) { LOG_E("设备上报 JSON 分配失败"); return -1; }
    if (!cJSON_AddStringToObject(root, "mac", mac ? mac : "")) {
        cJSON_Delete(root);
        LOG_E("设备上报 JSON 字段分配失败");
        return -1;
    }

    int n_hdrs = 0;
    const char *hdrs[4];
    char h_id[320], h_ts[320], h_nonce[320], h_sig[320];

    if (device_key && device_key[0]) {
        /* Signed report (scenario 1): prove identity via HMAC signature.
         * device_id goes in X-Device-Id header, NOT in body. */
        char ts_str[32];
        snprintf(ts_str, sizeof(ts_str), "%ld", (long)time(NULL));

        char nonce[17];
        if (rand_hex(nonce, 8) != 0) {
            LOG_E("无法生成 Report 签名随机数");
            cJSON_Delete(root);
            return -1;
        }

        char raw[320];
        snprintf(raw, sizeof(raw), "%s%s%s",
                 device_id ? device_id : "", ts_str, nonce);

        char sig[64];
        if (hmac_sha256_b64(device_key, raw, sig, sizeof(sig)) != 0) {
            LOG_E("HMAC-SHA256 签名失败");
            cJSON_Delete(root);
            return -1;
        }

        snprintf(h_id,   sizeof(h_id),   "X-Device-Id: %s", device_id);
        snprintf(h_ts,   sizeof(h_ts),   "X-Timestamp: %s",  ts_str);
        snprintf(h_nonce, sizeof(h_nonce), "X-Nonce: %s",     nonce);
        snprintf(h_sig,  sizeof(h_sig),  "X-Signature: %s",   sig);

        hdrs[0] = h_id;  hdrs[1] = h_ts;
        hdrs[2] = h_nonce; hdrs[3] = h_sig;
        n_hdrs = 4;
        LOG_D("step 1  POST %s (signed) device_id=%s", url, device_id);
    } else if (device_id && device_id[0]) {
        /* Scenario 2 but caller passed device_id without key —
         * don't put it in body or it'll be rejected (scenario 3, 6014). */
        LOG_D("step 1  POST %s payload (device_key not provided; device_id omitted)", url);
    } else {
        LOG_D("step 1  POST %s payload=%s", url, "...");
    }

    char *json_str = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json_str) { LOG_E("设备上报 JSON 序列化失败"); return -1; }
    STR_COPY(payload, json_str);
    free(json_str);

    char body_buf[4096];
    StrBuf body;
    sb_init(&body, body_buf, sizeof(body_buf));

    long http_code = 0;
    if (http_post_ex(url, payload, hdrs, n_hdrs, &body, &http_code,
                     &result->retry_after_seconds) != 0) {
        LOG_E("report_device HTTP 请求失败");
        return -1;
    }

    LOG_D("step 1  response HTTP:%ld code=%d", http_code, json_code(body.buf));

    int code = json_code(body.buf);
    if (code == 429 || http_code == 429) {
        if(!result->retry_after_seconds) result->retry_after_seconds=190;
        LOG_E("请求频率限制 (429)，请稍后重试");
        return -1;
    }
    if (code == 40901 || http_code == 409) {
        if(!result->retry_after_seconds) result->retry_after_seconds=190;
        LOG_E("上一验证码仍有效 (40901)，请等待");
        return -1;
    }
    if (code == 6014) {
        LOG_E("设备ID不可信 (6014) — 需提供 device_key 以启用签名上报");
        return -1;
    }
    if (code != 200 || http_code != 200) {
        /* Try to get msg from response */
        cJSON *r = cJSON_Parse(body.buf);
        cJSON *msg = r ? cJSON_GetObjectItem(r, "msg") : NULL;
        LOG_E("设备上报失败 code=%d msg=%s", code,
              (msg && cJSON_IsString(msg)) ? msg->valuestring : "?");
        cJSON_Delete(r);
        return -1;
    }

    /* Extract data fields */
    if(json_data_str(body.buf,"code",result->code,sizeof(result->code)) ||
       json_data_str(body.buf,"temp_token",result->temp_token,sizeof(result->temp_token)) ||
       json_data_str(body.buf,"temp_client_id",result->temp_client_id,sizeof(result->temp_client_id)) ||
       strlen(result->code)!=6 || strspn(result->code,"0123456789")!=6) {
        LOG_E("绑定响应缺少有效验证码或临时凭证，拒绝使用截断/不完整字段");
        return -1;
    }
    LOG_I("Verification code: %s", result->code);
    int64_t expires = device_protocol_token_expiry(result->temp_token);
    if (expires <= 0) expires = (int64_t)time(NULL) + 190;
    device_observe_phase(DEVICE_OBS_BINDING, "Enter the binding code in Xiaotai", "");
    device_observe_binding(result->code, expires);
    LOG_D("临时 MQTT 凭证已获取（敏感内容已隐藏）");
    LOG_I("temp_client  : %s", result->temp_client_id);
    return 0;
}

/* =========================================================================
 *  Token exchange
 * ========================================================================= */

int get_mqtt_token(const char *server,
                   const char *device_id, const char *device_key,
                   const char *mac,
                   char *token_out, size_t token_size) {
    char url[512];
    snprintf(url, sizeof(url), "%s/v1/device/token", server);

    /* Build signature */
    char ts_str[32];
    snprintf(ts_str, sizeof(ts_str), "%ld", (long)time(NULL));

    char nonce[17];
    if (rand_hex(nonce, 8) != 0) {
        LOG_E("无法生成 Token 签名随机数");
        return -1;
    }

    char raw[320];
    snprintf(raw, sizeof(raw), "%s%s%s", device_id, ts_str, nonce);

    char sig[64];
    if (hmac_sha256_b64(device_key, raw, sig, sizeof(sig)) != 0) {
        LOG_E("HMAC-SHA256 签名失败");
        return -1;
    }

    /* Build headers */
    char h_id[320], h_ts[320], h_nonce[320], h_mac[320], h_sig[320];
    snprintf(h_id,   sizeof(h_id),   "X-Device-Id: %s", device_id);
    snprintf(h_ts,   sizeof(h_ts),   "X-Timestamp: %s", ts_str);
    snprintf(h_nonce, sizeof(h_nonce),"X-Nonce: %s", nonce);
    snprintf(h_mac,  sizeof(h_mac),  "X-Mac: %s", mac ? mac : "");
    snprintf(h_sig,  sizeof(h_sig),  "X-Signature: %s", sig);

    const char *hdrs[] = { h_id, h_ts, h_nonce, h_mac, h_sig };
    LOG_D("step 1/4  POST %s  headers={X-Device-Id:%s X-Timestamp:%s X-Nonce:%s X-Signature:<hidden>}",
          url, device_id, ts_str, nonce);

    char body_buf[4096];
    StrBuf body;
    sb_init(&body, body_buf, sizeof(body_buf));

    long http_code = 0;
    if (http_post(url, "", hdrs, 5, &body, &http_code) != 0) {
        LOG_E("get_mqtt_token HTTP 请求失败");
        return -1;
    }

    LOG_D("step 1/4  response HTTP:%ld code=%d", http_code, json_code(body.buf));

    int code = json_code(body.buf);
    if (code == 6006) {
        LOG_W("设备已被解绑 (6006)，需重新通过验证码绑定");
        return -2;  /* special: caller should restart unbound flow */
    }
    if (code != 200) {
        char server_msg[512] = {0};
        const char *msg = json_root_str(body.buf, "msg", server_msg,
                                        sizeof(server_msg)) == 0
                              ? server_msg
                              : "服务器未返回错误说明";
        LOG_E("get_mqtt_token 失败 code=%d: %s", code, msg);
        return -1;
    }

    if(json_data_str(body.buf,"mqtt_token",token_out,token_size)) {
        LOG_E("mqtt_token 缺失、为空或超出容量"); return -1;
    }
    LOG_I("mqtt_token 获取成功；到期时间以服务端凭证为准");
    LOG_D("MQTT 凭证已获取（敏感内容已隐藏）");
    return 0;
}

/* =========================================================================
 *  Temporary MQTT (wait for auth_grant)
 * ========================================================================= */

/** Temporary MQTT callbacks only stage grants; the control thread persists
 * credentials before publishing ACK. All state is protected by mtx. */
typedef struct {
    char client_id[64], device_id[64], device_key[256];
    pthread_mutex_t mtx;
    pthread_cond_t cond;
    int done, connect_rc, ack_mid, grant_seen, persisted, allow_empty;
} TempMqttCtx;

static void _temp_fail(TempMqttCtx *ctx,int rc) {
    pthread_mutex_lock(&ctx->mtx);
    ctx->connect_rc=rc?rc:-1; ctx->done=1;
    pthread_cond_signal(&ctx->cond);
    pthread_mutex_unlock(&ctx->mtx);
}
static void _temp_on_connect(struct mosquitto *mq,void *obj,int rc) {
    TempMqttCtx *ctx=obj;
    if(rc) {
        LOG_E("临时 MQTT 连接被拒绝 rc=%d；将重新获取凭证",rc);
        device_recovery_report(DEVICE_RECOVERY_MQTT,rc,"临时 MQTT 连接被拒绝");
        _temp_fail(ctx,rc); return;
    }
    char topic[128]; snprintf(topic,sizeof(topic),"device/%s/cmd",ctx->client_id);
    rc=mosquitto_subscribe(mq,NULL,topic,1);
    if(rc) { _temp_fail(ctx,rc); return; }
    LOG_I("临时 MQTT 已连接并请求订阅，等待 auth_grant");
}
static void _temp_on_disconnect(struct mosquitto *mq,void *obj,int rc) {
    (void)mq; (void)obj;
    if(rc && !g_stop) LOG_W("临时 MQTT 断开 rc=%d；在凭证剩余期限内退避重连",rc);
}
static void _temp_on_subscribe(struct mosquitto *mq,void *obj,int mid,
                               int count,const int *granted) {
    (void)mq; (void)mid;
    if(count!=1 || !granted || granted[0]>2) {
        LOG_E("临时 MQTT 订阅被拒绝"); _temp_fail(obj,-1);
    }
}
static void _temp_on_publish(struct mosquitto *mq,void *obj,int mid) {
    (void)mq; TempMqttCtx *ctx=obj;
    pthread_mutex_lock(&ctx->mtx);
    if(ctx->persisted && ctx->ack_mid>0 && ctx->ack_mid==mid) {
        ctx->done=1; pthread_cond_signal(&ctx->cond);
    }
    pthread_mutex_unlock(&ctx->mtx);
}
static int _grant_string(const cJSON *value,size_t capacity) {
    return cJSON_IsString(value) && value->valuestring[0] &&
        strlen(value->valuestring)<capacity;
}
static void _temp_on_message(struct mosquitto *mq,void *obj,
                             const struct mosquitto_message *msg) {
    (void)mq; TempMqttCtx *ctx=obj;
    char topic[128]; snprintf(topic,sizeof(topic),"device/%s/cmd",ctx->client_id);
    if(!msg || !msg->topic || strcmp(topic,msg->topic) || msg->payloadlen<=0) return;
    cJSON *root=device_protocol_parse(msg->payload,(size_t)msg->payloadlen);
    if(!root) { LOG_W("拒绝无效的临时 MQTT JSON"); return; }
    const cJSON *type=cJSON_GetObjectItemCaseSensitive(root,"type");
    if(!cJSON_IsString(type) || strcmp(type->valuestring,"auth_grant")) {
        cJSON_Delete(root); return;
    }
    const cJSON *payload=cJSON_GetObjectItemCaseSensitive(root,"payload");
    const cJSON *did=payload?cJSON_GetObjectItemCaseSensitive(payload,"device_id"):NULL;
    const cJSON *key=payload?cJSON_GetObjectItemCaseSensitive(payload,"device_key"):NULL;
    int empty=!payload || (cJSON_IsObject(payload) && !payload->child);
    int valid=(empty && ctx->allow_empty) || (cJSON_IsObject(payload) &&
        _grant_string(did,sizeof(ctx->device_id)) &&
        _grant_string(key,sizeof(ctx->device_key)));
    if(!valid) {
        LOG_E("auth_grant 凭证不完整/超长，或无本地凭证却收到空授权；未确认绑定");
        cJSON_Delete(root); return;
    }
    pthread_mutex_lock(&ctx->mtx);
    if(ctx->grant_seen && !empty && (strcmp(ctx->device_id,did->valuestring) ||
                                      strcmp(ctx->device_key,key->valuestring))) {
        ctx->connect_rc=-1; ctx->done=1;
        LOG_E("重复 auth_grant 包含冲突身份；未确认绑定");
    } else if(!ctx->done) {
        if(!empty) {
            STR_COPY(ctx->device_id,did->valuestring);
            STR_COPY(ctx->device_key,key->valuestring);
        }
        ctx->grant_seen=1;
    }
    pthread_cond_signal(&ctx->cond);
    pthread_mutex_unlock(&ctx->mtx);
    cJSON_Delete(root);
}
/* Called with ctx mutex held by control thread; no callback writes credentials
 * while persistence is in progress. Publish happens only after durable save. */
static int _temp_commit_grant(struct mosquitto *mq,TempMqttCtx *ctx,const char *file) {
    if(!ctx->grant_seen || ctx->ack_mid>0 || ctx->done) return 0;
    if(!ctx->persisted) {
        if(device_identity_save(file,ctx->device_id,ctx->device_key)) {
            LOG_E("auth_grant 身份持久化失败，未发送 ACK");
            ctx->connect_rc=-1; ctx->done=1; return -1;
        }
        ctx->persisted=1;
    }
    char topic[128]; snprintf(topic,sizeof(topic),"device/%s/ack",ctx->client_id);
    const char *ack="{\"ack\":true}";
    int rc=mosquitto_publish(mq,&ctx->ack_mid,topic,(int)strlen(ack),ack,1,false);
    if(rc) { ctx->connect_rc=rc; ctx->done=1; return -1; }
    LOG_I("auth_grant 身份已持久化，等待绑定 ACK 确认");
    return 0;
}
int connect_temp_mqtt(const char *host,int port,const char *temp_client_id,
                      const char *temp_token,int timeout_sec,int use_tls,
                      char *device_id_out,size_t id_size,
                      char *device_key_out,size_t key_size,const char *creds_file) {
    if(!temp_client_id || !*temp_client_id || strlen(temp_client_id)>=64 ||
       !temp_token || !*temp_token || !device_id_out || id_size<64 ||
       !device_key_out || key_size<256 || !creds_file) return -1;
    int wait_seconds=device_protocol_temp_wait(temp_token,time(NULL),timeout_sec);
    if(!wait_seconds) { LOG_W("临时凭证已接近到期；不连接过期凭证"); return -1; }
    LOG_I("等待绑定最多 %d 秒（已扣除临时凭证到期余量）",wait_seconds);
    TempMqttCtx ctx={0};
    STR_COPY(ctx.client_id,temp_client_id); ctx.ack_mid=-1;
    ctx.allow_empty=device_id_out[0] && device_key_out[0];
    if(ctx.allow_empty) {
        STR_COPY(ctx.device_id,device_id_out); STR_COPY(ctx.device_key,device_key_out);
    }
    pthread_mutex_init(&ctx.mtx,NULL);
    pthread_condattr_t attr; pthread_condattr_init(&attr);
    if(pthread_condattr_setclock(&attr,CLOCK_MONOTONIC)) {
        pthread_condattr_destroy(&attr); pthread_mutex_destroy(&ctx.mtx); return -1;
    }
    pthread_cond_init(&ctx.cond,&attr); pthread_condattr_destroy(&attr);
    struct timespec deadline; clock_gettime(CLOCK_MONOTONIC,&deadline);
    deadline.tv_sec+=wait_seconds;
    int rc=-1, loop_started=0;
    if (_mqtt_ready()) {
        pthread_cond_destroy(&ctx.cond); pthread_mutex_destroy(&ctx.mtx);
        return -1;
    }
    struct mosquitto *mq=mosquitto_new(temp_client_id,true,&ctx);
    if(!mq) goto cleanup;
    if(mosquitto_int_option(mq,MOSQ_OPT_PROTOCOL_VERSION,MQTT_PROTOCOL_V311) ||
       mosquitto_username_pw_set(mq,temp_client_id,temp_token) ||
       _configure_mqtt_tls(mq,use_tls) ||
       mosquitto_reconnect_delay_set(mq,1,15,true)) goto cleanup;
    mosquitto_connect_callback_set(mq,_temp_on_connect);
    mosquitto_disconnect_callback_set(mq,_temp_on_disconnect);
    mosquitto_subscribe_callback_set(mq,_temp_on_subscribe);
    mosquitto_message_callback_set(mq,_temp_on_message);
    mosquitto_publish_callback_set(mq,_temp_on_publish);
    /* Async connection lets the deadline and SIGTERM bound DNS/connect retries. */
    if(mosquitto_connect_async(mq,host,port,30) || mosquitto_loop_start(mq)) goto cleanup;
    loop_started=1;
    pthread_mutex_lock(&ctx.mtx);
    while(!ctx.done && !g_stop) {
        struct timespec now; clock_gettime(CLOCK_MONOTONIC,&now);
        if(now.tv_sec>deadline.tv_sec ||
           (now.tv_sec==deadline.tv_sec && now.tv_nsec>=deadline.tv_nsec)) break;
        if(_temp_commit_grant(mq,&ctx,creds_file)) break;
        struct timespec tick=now; ++tick.tv_sec;
        if(tick.tv_sec>deadline.tv_sec ||
           (tick.tv_sec==deadline.tv_sec && tick.tv_nsec>deadline.tv_nsec)) tick=deadline;
        pthread_cond_timedwait(&ctx.cond,&ctx.mtx,&tick);
    }
    if(ctx.done && !ctx.connect_rc && ctx.persisted && ctx.grant_seen) {
        str_copy(device_id_out,id_size,ctx.device_id);
        str_copy(device_key_out,key_size,ctx.device_key); rc=0;
    } else if(!g_stop && !ctx.connect_rc) {
        LOG_W("绑定等待期限已到，尚未收到完整授权及 ACK 确认；稍后申请验证码");
    }
    pthread_mutex_unlock(&ctx.mtx);
cleanup:
    if(mq) {
        mosquitto_disconnect(mq);
        if(loop_started) mosquitto_loop_stop(mq,true);
        mosquitto_destroy(mq);
    }
    pthread_cond_destroy(&ctx.cond); pthread_mutex_destroy(&ctx.mtx);
    if (rc == 0) {
        device_observe_binding("", 0);
        device_observe_phase(DEVICE_OBS_CONNECTING, "Binding complete; connecting", "");
    }
    return rc;
}
/* =========================================================================
 *  Permanent MQTT (long-lived connection)
 * ========================================================================= */

typedef struct {
    struct mosquitto   *mq;
    const MqttMsgHandler *handler;
    void                 *ctx;
    volatile sig_atomic_t *stop_flag;
    char                  device_id[64];
    atomic_uint disconnected_at;
} PermMqttCtx;

static void _perm_on_connect(struct mosquitto *mq, void *obj, int rc) {
    PermMqttCtx *ctx = (PermMqttCtx *)obj;
    if (rc == 0) {
        atomic_store(&ctx->disconnected_at,0);
        LOG_I("step 2/4  永久 MQTT 连接成功  ClientID=sn_%s",
              ctx->device_id);

        char cmd_topic[128], notify_topic[128];
        snprintf(cmd_topic,    sizeof(cmd_topic),    "device/sn_%s/cmd",    ctx->device_id);
        snprintf(notify_topic, sizeof(notify_topic), "device/sn_%s/notify", ctx->device_id);
        if (mosquitto_subscribe(mq, NULL, cmd_topic, 1) != MOSQ_ERR_SUCCESS ||
            mosquitto_subscribe(mq, NULL, notify_topic, 1) != MOSQ_ERR_SUCCESS) {
            device_auth_request_restart();
            *ctx->stop_flag = 1;
            return;
        }
        LOG_I("step 3/4  设备已上线，长连接已建立 (Ctrl+C 退出)");
        device_observe_phase(DEVICE_OBS_ONLINE, "Online", "");
    } else {
        LOG_E("永久 MQTT 连接被拒绝 rc=%d", rc);
        device_observe_phase(DEVICE_OBS_ERROR, "Connection rejected", "Device authentication failed");
        device_recovery_report(DEVICE_RECOVERY_MQTT, rc,
                               "正式 MQTT 连接被拒绝");
        *ctx->stop_flag = 1;
        device_auth_request_restart();
    }
}

static void _perm_on_disconnect(struct mosquitto *mq, void *obj, int rc) {
    PermMqttCtx *ctx = (PermMqttCtx *)obj;
    (void)mq;
    if (*ctx->stop_flag) return;
    device_observe_phase(DEVICE_OBS_OFFLINE, "Reconnecting", "Network connection lost");
    atomic_store(&ctx->disconnected_at,(unsigned)(now_ms()/1000));
    if (rc == 0x98 || rc == 0x99) {
        LOG_W("Token 已过期 (rc=%#x)，请重新获取 mqtt_token 并重连", rc);
        device_recovery_report(DEVICE_RECOVERY_MQTT, rc,
                               "MQTT Token 已过期");
        device_auth_request_restart();
        *ctx->stop_flag = 1;
    } else if (rc != 0) {
        LOG_W("MQTT 断开 rc=%d，自动重连中...", rc);
        device_recovery_report(DEVICE_RECOVERY_MQTT, rc,
                               "MQTT 非主动断开");
    }
}

static void _perm_on_message(struct mosquitto *mq, void *obj,
                             const struct mosquitto_message *msg) {
    PermMqttCtx *ctx = (PermMqttCtx *)obj;
    const char *raw = (const char *)msg->payload;
    /* Auto-ACK for /cmd topics */
    if (strstr(msg->topic, "/cmd")) {
        char ack_topic[128];
        snprintf(ack_topic, sizeof(ack_topic), "device/sn_%s/ack", ctx->device_id);
        const char *ack = "{\"ack\":true}";
        mosquitto_publish(mq, NULL, ack_topic, (int)strlen(ack), ack, 1, 0);
    }

    cJSON *root = msg->payloadlen > 0 ?
        device_protocol_parse(raw, (size_t)msg->payloadlen) : NULL;
    if (!root) {
        LOG_E("MQTT JSON parse failed [%s], body omitted (%d bytes)",
              msg->topic, msg->payloadlen);
        if(ctx->handler && ctx->handler->on_notification_overflow)
            ctx->handler->on_notification_overflow(ctx->ctx);
        return;
    }

    cJSON *type    = cJSON_GetObjectItem(root, "type");
    cJSON *channel = cJSON_GetObjectItem(root, "channel");
    cJSON *payload = cJSON_GetObjectItem(root, "payload");

    const char *t = type    && cJSON_IsString(type)    ? type->valuestring    : "";
    const char *ch = channel && cJSON_IsString(channel) ? channel->valuestring : "";

    if (strcmp(t,"room_assignment_changed")==0) {
        int64_t version=device_protocol_assignment_version(root);
        if(ctx->handler && ctx->handler->on_room_assignment_changed && version>0)
            ctx->handler->on_room_assignment_changed(ctx->ctx,version);
    } else if (strcmp(t,"room_closed")==0) {
        const cJSON *id=cJSON_GetObjectItemCaseSensitive(root,"room_id");
        int64_t version=device_protocol_assignment_version(root);
        if(ctx->handler && ctx->handler->on_room_closed && cJSON_IsString(id) && version>0)
            ctx->handler->on_room_closed(ctx->ctx,id->valuestring,version);
    } else if (strcmp(t, "unbind") == 0) {
        LOG_W("收到解绑通知，断开连接（凭证已保留）...");
        if(ctx->handler && ctx->handler->on_unbind)ctx->handler->on_unbind(ctx->ctx);
        *ctx->stop_flag = 1;
        device_auth_request_restart();
    } else if ((!strcmp(t,"recognition_result") && !strcmp(ch,"recognition")) ||
               !strcmp(t,"recognition_config_changed")) {
        if(ctx->handler && ctx->handler->on_recognition_notify)
            ctx->handler->on_recognition_notify(ctx->ctx,t,payload);
    } else if (strcmp(t, "call_incoming") == 0 && strcmp(ch, "wx") == 0) {
        if (ctx->handler && ctx->handler->on_call_incoming)
            ctx->handler->on_call_incoming(ctx->ctx, payload);
    } else if (strcmp(t, "callers_update") == 0 && strcmp(ch, "wx") == 0) {
        if (ctx->handler && ctx->handler->on_callers_update)
            ctx->handler->on_callers_update(ctx->ctx);
    } else if (strcmp(t, "call_cancel") == 0 && strcmp(ch, "wx") == 0) {
        if (ctx->handler && ctx->handler->on_call_cancel)
            ctx->handler->on_call_cancel(ctx->ctx, payload);
    }

    /* channel=device (device-to-device P2P call) */
    if (strcmp(ch, "device") == 0) {
        if (strcmp(t, "call_incoming") == 0) {
            if (ctx->handler && ctx->handler->on_device_call_incoming)
                ctx->handler->on_device_call_incoming(ctx->ctx, payload);
        } else if (strcmp(t, "room_cancel") == 0) {
            if (ctx->handler && ctx->handler->on_device_room_cancel)
                ctx->handler->on_device_room_cancel(ctx->ctx, payload);
        } else if (strcmp(t, "call_reject") == 0) {
            if (ctx->handler && ctx->handler->on_device_call_reject)
                ctx->handler->on_device_call_reject(ctx->ctx, payload);
        } else if (strcmp(t, "callers_update") == 0) {
            if (ctx->handler && ctx->handler->on_device_callers_update_ex)
                ctx->handler->on_device_callers_update_ex(ctx->ctx, payload);
            else if (ctx->handler && ctx->handler->on_device_callers_update)
                ctx->handler->on_device_callers_update(ctx->ctx);
        } else if (strcmp(t, "callee_answered") == 0) {
            if (ctx->handler && ctx->handler->on_device_callee_answered)
                ctx->handler->on_device_callee_answered(ctx->ctx, payload);
        }
    }

    cJSON_Delete(root);
}

/** Heartbeat thread: publish every 30 seconds. */
static void *_heartbeat_thread(void *arg) {
    PermMqttCtx *ctx = (PermMqttCtx *)arg;
    int seq = 0;
    int ticks = 0;  /* count 1s ticks, publish every 30 */

    while (!*ctx->stop_flag) {
        sleep_ms(1000);
        if (*ctx->stop_flag) break;
        if (++ticks < 30) continue;
        ticks = 0;

        seq++;
        char hb_topic[128];
        snprintf(hb_topic, sizeof(hb_topic), "device/sn_%s/up", ctx->device_id);

        char payload[128];
        snprintf(payload, sizeof(payload),
                 "{\"type\":\"heartbeat\",\"seq\":%d,\"ts\":%ld}", seq, (long)time(NULL));

        mosquitto_publish(ctx->mq, NULL, hb_topic, (int)strlen(payload), payload, 0, 0);
    }
    return NULL;
}

int connect_mqtt_blocking(const char *host, int port,
                          const char *device_id, const char *mqtt_token,
                          const MqttMsgHandler *handler, void *ctx_ptr,
                          volatile sig_atomic_t *stop_flag, int use_tls) {
    char client_id[128];
    snprintf(client_id, sizeof(client_id), "sn_%s", device_id);

    PermMqttCtx ctx_obj;
    memset(&ctx_obj, 0, sizeof(ctx_obj));
    atomic_init(&ctx_obj.disconnected_at,(unsigned)(now_ms()/1000));
    ctx_obj.handler   = handler;
    ctx_obj.ctx       = ctx_ptr;
    ctx_obj.stop_flag = stop_flag;
    STR_COPY(ctx_obj.device_id, device_id);

    if (_mqtt_ready()) return -1;

    struct mosquitto *mq = mosquitto_new(client_id, true, &ctx_obj);
    if (!mq) {
        LOG_E("mosquitto_new 失败");
        return -1;
    }

    mosquitto_int_option(mq, MOSQ_OPT_PROTOCOL_VERSION, MQTT_PROTOCOL_V311);
    mosquitto_username_pw_set(mq, device_id, mqtt_token);
    mosquitto_reconnect_delay_set(mq,1,30,true);
    if (_configure_mqtt_tls(mq, use_tls) != 0) {
        mosquitto_destroy(mq);
        return -1;
    }

    mosquitto_connect_callback_set(mq, _perm_on_connect);
    mosquitto_disconnect_callback_set(mq, _perm_on_disconnect);
    mosquitto_message_callback_set(mq, _perm_on_message);

    LOG_D("MQTT connect params: ClientID=%s Username=%s TLS=%d", client_id, device_id, use_tls);

    int rc = mosquitto_connect_async(mq, host, port, 60);
    if (rc != MOSQ_ERR_SUCCESS) {
        LOG_E("mosquitto_connect 失败: %s", mosquitto_strerror(rc));
        device_recovery_report(DEVICE_RECOVERY_MQTT, rc,
                               "正式 MQTT 初始连接失败");
        mosquitto_destroy(mq);
        return -1;
    }

    ctx_obj.mq = mq;
    rc = mosquitto_loop_start(mq);
    if (rc != MOSQ_ERR_SUCCESS) {
        LOG_E("mosquitto_loop_start 失败: %s", mosquitto_strerror(rc));
        mosquitto_destroy(mq);
        return -1;
    }

    /* Start heartbeat thread — joined before cleanup so it never outlives ctx_obj/mq */
    pthread_t hb_tid;
    if (pthread_create(&hb_tid, NULL, _heartbeat_thread, &ctx_obj) != 0) {
        LOG_E("无法创建 MQTT 心跳线程");
        mosquitto_loop_stop(mq, true);
        mosquitto_destroy(mq);
        return -1;
    }

    /* Rebuild ALL token consumers before expiry; do not reconnect forever
     * with stale credentials. JWT payload is used only as a scheduling hint. */
    int64_t refresh_at=now_ms()+1000*device_protocol_refresh_delay(mqtt_token,time(NULL));
    while (!*stop_flag) {
        unsigned disconnected=atomic_load(&ctx_obj.disconnected_at);
        if (now_ms()>=refresh_at ||
            (disconnected && (unsigned)(now_ms()/1000)-disconnected>=120)) {
            LOG_I("Renewing credentials/recovering MQTT through orderly restart");
            device_auth_request_restart();
            *stop_flag=1;
            break;
        }
        sleep_ms(500);
    }

    pthread_join(hb_tid, NULL);  /* wait for heartbeat to exit before destroying mq */
    mosquitto_loop_stop(mq, true);  /* force stop — don't wait for blocked TLS socket */
    mosquitto_disconnect(mq);
    mosquitto_destroy(mq);

    LOG_I("MQTT 已断开");
    return device_auth_restart_requested()?DEVICE_RESTART_TEMPORARY:0;
}


/* Parse an optional boolean profile value; empty returns 0. */
static int presentation_bool(const char *name, const char *value, int *out) {
    if (!value || value[0] == '\0') return 0;
    if (strcmp(value, "1") == 0 || strcasecmp(value, "true") == 0 ||
        strcasecmp(value, "yes") == 0 || strcasecmp(value, "on") == 0) {
        *out = 1;
        return 1;
    }
    if (strcmp(value, "0") == 0 || strcasecmp(value, "false") == 0 ||
        strcasecmp(value, "no") == 0 || strcasecmp(value, "off") == 0) {
        *out = 0;
        return 1;
    }
    LOG_W("%s 必须是 true/false，已忽略", name);
    return 0;
}

/* Whether an aspect ratio uses the width:height (1-9999) form. */
static int aspect_wh_valid(const char *s) {
    if (!s) return 0;
    const char *colon = strchr(s, ':');
    if (!colon || colon == s || colon[1] == '\0' || strchr(colon + 1, ':'))
        return 0;
    size_t width_len = (size_t)(colon - s);
    size_t height_len = strlen(colon + 1);
    if (width_len > 4 || height_len > 4 || s[0] == '0' || colon[1] == '0')
        return 0;
    for (const char *p = s; p < colon; ++p)
        if (*p < '0' || *p > '9') return 0;
    for (const char *p = colon + 1; *p; ++p)
        if (*p < '0' || *p > '9') return 0;
    return 1;
}

/* 按 STREAM_* 环境变量生成实时查看画布呈现字段；片段以逗号开头，
 * 供 stream 场景 JSON 直接拼接，未设置任何字段时为空串。 */
static int stream_presentation_json(char *out, size_t capacity,
                                    const StreamPresentation *presentation) {
    if (!out || capacity == 0) return -1;
    out[0] = '\0';
    size_t pos = 0;
    if (!presentation) return 0;
    const char *aspect = presentation->aspect_ratio;
    if (aspect && aspect[0] != '\0') {
        char *end = NULL;
        double parsed = strtod(aspect, &end);
        if (end != aspect && *end == '\0' && isfinite(parsed) && parsed > 0) {
            pos += (size_t)snprintf(out + pos, capacity - pos,
                                    ",\"aspect_ratio\":%.10g", parsed);
        } else if (aspect_wh_valid(aspect)) {
            pos += (size_t)snprintf(out + pos, capacity - pos,
                                    ",\"aspect_ratio\":\"%s\"", aspect);
        } else {
            LOG_W("STREAM_ASPECT_RATIO 仅支持正数或 宽:高，已忽略");
        }
    }
    const char *object_fit = presentation->object_fit;
    if (object_fit && object_fit[0] != '\0') {
        if (strcmp(object_fit, "fill") == 0 || strcmp(object_fit, "contain") == 0 ||
            strcmp(object_fit, "cover") == 0) {
            pos += (size_t)snprintf(out + pos, capacity - pos,
                                    ",\"object_fit\":\"%s\"", object_fit);
        } else {
            LOG_W("STREAM_OBJECT_FIT 仅支持 fill/contain/cover，已忽略");
        }
    }
    const char *rotation_env = presentation->camera_rotation;
    if (rotation_env && rotation_env[0] != '\0') {
        char *end = NULL;
        long parsed = strtol(rotation_env, &end, 10);
        if (end != rotation_env && *end == '\0' &&
            (parsed == 0 || parsed == 90 || parsed == 180 || parsed == 270)) {
            pos += (size_t)snprintf(out + pos, capacity - pos,
                                    ",\"camera_rotation\":%ld", parsed);
        } else {
            LOG_W("STREAM_CAMERA_ROTATION 仅支持 0/90/180/270，已忽略");
        }
    }
    int mirror = 0;
    if (presentation_bool("STREAM_HOR_MIRROR", presentation->hor_mirror, &mirror))
        pos += (size_t)snprintf(out + pos, capacity - pos,
                                ",\"hor_mirror\":%s", mirror ? "true" : "false");
    if (presentation_bool("STREAM_VERT_MIRROR", presentation->vert_mirror, &mirror))
        pos += (size_t)snprintf(out + pos, capacity - pos,
                                ",\"vert_mirror\":%s", mirror ? "true" : "false");
    if (pos >= capacity) { out[0] = '\0'; return -1; }
    return 0;
}

int device_media_profile_json(char *out, size_t capacity,
                              const char *up_audio, const char *down_audio,
                              const char *up_video, const char *down_video,
                              int has_video, const char *voip_profile,
                              const StreamPresentation *presentation) {
    const AudioFormat *up = audio_format_find(up_audio);
    const AudioFormat *down = audio_format_find(down_audio);
    const VideoFormat *up_v = video_format_find(up_video);
    const VideoFormat *down_v = video_format_find(down_video);
    int has_down_video=has_video && down_v && strcmp(down_v->codec,"none") != 0;
    if (!out || capacity == 0 || !up || !down ||
        (has_video && (!up_v || !down_v)) || !voip_profile) return -1;
    /* STREAM_* 画布呈现字段（可选）；片段以逗号开头，未设置时为空串。 */
    char stream_pres[256];
    if (stream_presentation_json(stream_pres, sizeof(stream_pres), presentation) != 0) return -1;
    /* Only constant codec names from the format registry enter the JSON. */
    int n = snprintf(out, capacity,
        "{\"hardware\":{\"chip_model\":\"%s\",\"board_model\":\"%s\"},"
        "\"firmware_family\":\"xiaotai\",\"firmware_version\":\"%s\",\"build_number\":%d,\"profiles\":{"
        "\"stream\":{\"up_audio_streamid\":%d,\"up_video_streamid\":%d,"
        "\"down_audio_streamid\":14,\"down_video_streamid\":15,\"up_audio_mt\":[\"%s\"],\"up_video_mt\":%s%s%s,"
        "\"down_audio_mt\":[\"%s\"],\"down_video_mt\":[],"
        "\"audio_rate\":%d,\"audio_channels\":1%s},"
        "\"call\":{\"up_audio_mt\":[\"%s\"],\"up_video_mt\":%s%s%s,"
        "\"down_audio_mt\":[\"%s\"],\"down_video_mt\":%s%s%s,"
        "\"audio_rate\":%d,\"audio_channels\":1,\"no_video\":%s},"
        "\"voip\":%s}}",
        DEVICE_SIM_CHIP_MODEL, DEVICE_SIM_BOARD_MODEL, DEVICE_SIM_FIRMWARE_VERSION, DEVICE_SIM_BUILD_NUMBER,
        STREAM_ID_AUDIO, STREAM_ID_VIDEO,
        up->codec, has_video ? "[\"" : "[", has_video ? up_v->codec : "", has_video ? "\"]" : "]",
        down->codec, down->sample_rate, stream_pres,
        up->codec, has_video ? "[\"" : "[", has_video ? up_v->codec : "", has_video ? "\"]" : "]",
        down->codec, has_down_video ? "[\"" : "[", has_down_video ? down_v->codec : "", has_down_video ? "\"]" : "]",
        down->sample_rate, has_video ? "false" : "true", voip_profile);
    if (n < 0 || (size_t)n >= capacity) { out[0] = '\0'; return -1; }
    return 0;
}

int report_device_media(const char *server, const char *mqtt_token,
                         const char *json) {
    if (!server || !mqtt_token || !json) return -1;
    char url[512], auth[1024], buffer[4096];
    int n = snprintf(url, sizeof(url), "%s/v1/device/profile", server);
    if (n < 0 || (size_t)n >= sizeof(url)) return -1;
    n = snprintf(auth, sizeof(auth), "Authorization: Bearer %s", mqtt_token);
    if (n < 0 || (size_t)n >= sizeof(auth)) return -1;
    const char *headers[] = {auth};
    for (int attempt = 0; attempt < 3 && !g_stop; attempt++) {
        StrBuf body;
        sb_init(&body, buffer, sizeof(buffer));
        long status = 0;
        int rc = http_post(url, json, headers, 1, &body, &status);
        int code = rc == 0 ? json_code(body.buf) : -1;
        if (rc == 0 && status == 200 && code == 200) {
            LOG_I("设备媒体能力上报成功");
            return 0;
        }
        LOG_W("媒体能力上报未完成 (HTTP %ld code=%d)", status, code);
        if (rc == 0 && status < 500 && status != 429) break;
        if (attempt < 2) {
            for (int i = 0; i < (1 << attempt) * 10 && !g_stop; i++)
                device_platform_sleep_ms(100);
        }
    }
    return -1;
}
