// SPDX-License-Identifier: MIT
#include "xiaotai/port/http.h"
#include "xiaotai/port/mqtt.h"
#include "xiaotai/port/os.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <pthread.h>
#include "loopback.h"
#include "../trust.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include <curl/curl.h>

/* Check both copies before the allocator receives them. */
static _Thread_local const char *line;
static _Thread_local size_t bytes;
static _Thread_local unsigned temporaries, lists;
static _Thread_local int reject_append;
void __real_free(void *);
struct curl_slist *__real_curl_slist_append(struct curl_slist *, const char *);
void __real_curl_slist_free_all(struct curl_slist *);
struct curl_slist *__wrap_curl_slist_append(struct curl_slist *p, const char *v)
{
    if (!strcmp(v, "Expect:") || !strcmp(v, "Content-Type:")) return __real_curl_slist_append(p, v);
    assert(!line);
    line = v;
    bytes = strlen(v);
    if (reject_append) return NULL;
    return __real_curl_slist_append(p, v);
}
void __wrap_free(void *p)
{
    if (p && p == line) {
        for (size_t i = 0; i < bytes; ++i) assert(!line[i]);
        ++temporaries;
        line = NULL;
    }
    __real_free(p);
}
void __wrap_curl_slist_free_all(struct curl_slist *p)
{
    if (p) {
        assert(!line);
        for (struct curl_slist *q = p; q; q = q->next) assert(!q->data[0]);
        for (size_t i = 0; i < bytes; ++i) assert(!p->data[i]);
        ++lists;
    }
    __real_curl_slist_free_all(p);
}

static xiaotai_mqtt_t *mq;
static int32_t sub, pub;
static size_t fragments;
static atomic_int received, published, awake, subscribed, connects;

static void callback(void *ctx, const xiaotai_mqtt_event_t *e)
{
    (void)ctx;
    if (e->kind == XIAOTAI_MQTT_CONNECTED) {
        atomic_fetch_add(&connects, 1);
        const xiaotai_mqtt_topic_t topics[] = {{"test/update",1},{"test/cmd",1}};
        assert(xiaotai_mqtt_subscribe(mq, topics, 2, &sub) == 0);
    } else if (e->kind == XIAOTAI_MQTT_SUBSCRIBED) {
        assert(e->message_id == sub && e->granted_count == 2);
        assert(e->granted[0] == 1 && e->granted[1] == 0x80);
        atomic_fetch_add(&subscribed, 1);
        assert(!xiaotai_mqtt_publish(mq, "test/up", "ok", 2, 1, XIAOTAI_MQTT_SEND_QUEUED, &pub));
        assert(xiaotai_mqtt_publish(mq, "test/up", "0123456789", 10, 1, XIAOTAI_MQTT_SEND_QUEUED, NULL)
               == XIAOTAI_ERR_NO_MEM);
    } else if (e->kind == XIAOTAI_MQTT_PUBLISHED) {
        assert(pub > 0 && e->message_id == pub);
        atomic_fetch_add(&published, 1);
    } else if (e->kind == XIAOTAI_MQTT_DATA) {
        assert(e->size <= 512 && e->topic_size == 11 && !memcmp(e->topic,"test/update",11));
        assert(e->offset == fragments && e->total == 1301);
        for (size_t i=0; i<e->size; ++i) assert(e->data[i] == 0x5a);
        fragments += e->size;
        if (fragments == e->total) {
            fragments = 0;
            atomic_fetch_add(&received, 1);
        }
    } else if (e->kind == XIAOTAI_MQTT_WAKE) {
        atomic_fetch_add(&awake, 1);
    }
}

static void echo_http(int server)
{
    int fd = next_peer(server);
    FILE *in = fdopen(fd, "r");
    assert(in);
    for (unsigned i = 0; i < 2; ++i) {
        char line[512];
        assert(fgets(line, sizeof(line), in) && !strcmp(line, "POST /echo HTTP/1.1\r\n"));
        do {
            assert(fgets(line, sizeof(line), in));
        } while (strcmp(line, "\r\n"));
        assert(fgetc(in) == 'p');
        const char ok[] = "HTTP/1.1 200 OK\r\nContent-Length: 4\r\nContent-Type: text/plain\r\n\r\nping";
        assert(send(fd, ok, sizeof(ok)-1, MSG_NOSIGNAL) == (ssize_t)sizeof(ok)-1);
    }
    fclose(in);
}

static void mqtt_cycle(int server)
{
    int fd = accept_client(server);
    /* MQTT 3.1.1. Both requests fit a single remaining-length byte. */
    uint8_t frame[128];
    const char topics[] = "\x00\x0b" "test/update\x01\x00\x08" "test/cmd\x01";
    assert(recv(fd, frame, 2, MSG_WAITALL) == 2 && frame[0] == 0x82);
    size_t n = frame[1];
    assert(n == sizeof(topics)-1+2 && recv(fd, frame, n, MSG_WAITALL) == (ssize_t)n);
    assert(!memcmp(frame+2, topics, sizeof(topics)-1));
    uint8_t ack[] = {0x90, 4, frame[0], frame[1], 1, 0x80};
    assert(write(fd, ack, sizeof(ack)) == (ssize_t)sizeof(ack));
    assert(recv(fd, frame, 2, MSG_WAITALL) == 2 && frame[0] == 0x32 && frame[1] == 13);
    assert(recv(fd, frame, 13, MSG_WAITALL) == 13);
    assert(!memcmp(frame, "\x00\x07" "test/up", 9) && !memcmp(frame+11, "ok", 2));
    uint8_t puback[] = {0x40, 2, frame[9], frame[10]};
    assert(write(fd, puback, sizeof(puback)) == (ssize_t)sizeof(puback));
    const char prefix[] = "\x30\xa2\x0a\x00\x0b" "test/update";
    char body[1301];
    memset(body, 'Z', sizeof(body));
    assert(write(fd, prefix, sizeof(prefix)-1) == (ssize_t)sizeof(prefix)-1);
    assert(write(fd, body, sizeof(body)) == (ssize_t)sizeof(body));
    /* Keep the connection up until the tested stop path disconnects. */
    assert(recv(fd, frame, 2, 0) >= 0);
    close(fd);
}

static void *peer(void *arg)
{
    int server = *(int *)arg;
    echo_http(server);
    mqtt_cycle(server);
    mqtt_cycle(server);
    return NULL;
}

int main(void)
{
    /* Use a private process environment, before starting any threads. */
    assert(!unsetenv("XIAOTAI_CA_FILE"));
    assert(!strcmp(xt_ca_path(), "/etc/ssl/certs/ca-certificates.crt"));
    assert(!setenv("XIAOTAI_CA_FILE", "/test-only/private-ca.pem", 1));
    assert(!strcmp(xt_ca_path(), "/test-only/private-ca.pem"));
    assert(!unsetenv("XIAOTAI_CA_FILE"));
    uint16_t port;
    int server = loopback_open(&port);
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, peer, &server));
    char url[100], type[64];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/echo", (unsigned)port);
    xiaotai_http_t *http = NULL;
    assert(!xiaotai_http_create(NULL, &http));
    uint8_t bytes[64] = {0};
    xiaotai_http_capture_t h = {.name="Content-Type",.value=type,.capacity=sizeof(type)};
    xiaotai_http_request_t req = {.method=XIAOTAI_HTTP_POST, .url=url, .body="p", .body_size=1,
                                 .timeout_ms=5000, .keep_alive=true};
    xiaotai_http_response_t res = {.body=bytes,.capacity=sizeof(bytes),.captures=&h,.capture_count=1};
    const xiaotai_http_header_t auth = {.name="Authorization", .value="Bearer test-only"};
    req.headers = &auth;
    req.header_count = 1;
    reject_append = 1;
    assert(xiaotai_http_perform(http, &req, &res) == XIAOTAI_ERR_NO_MEM);
    assert(temporaries == 1 && lists == 0);
    reject_append = 0;
    assert(!xiaotai_http_perform(http, &req, &res));
    assert(res.status==200 && res.size==4 && !memcmp(bytes,"ping",4) && !strcmp(type,"text/plain"));
    res.capacity = 2;
    assert(xiaotai_http_perform(http,&req,&res)==XIAOTAI_ERR_INVALID_SIZE);
    assert(temporaries == 3 && lists == 2 && !line);
    xiaotai_http_destroy(http);
    snprintf(url, sizeof(url), "mqtt://127.0.0.1:%u", (unsigned)port);
    xiaotai_mqtt_config_t config = {.client_id="test",.uri=url,.handler=callback,
        .rx_buffer_bytes=512,.reconnect_ms=100,.outbox_limit_bytes=24};
    assert(!xiaotai_mqtt_create(&config,&mq));
    memset(url,0,sizeof(url));
    for (int cycle=1; cycle<=2; ++cycle) {
        assert(!xiaotai_mqtt_start(mq));
        assert(xiaotai_mqtt_destroy(mq)==XIAOTAI_ERR_INVALID_STATE);
        assert(!xiaotai_mqtt_wake(mq));
        for (int t=0; t<1200 && (received<cycle || published<cycle || awake<cycle); ++t)
            xiaotai_delay_ms(10);
        assert(awake==cycle && subscribed==cycle && connects==cycle && published==cycle && received==cycle);
        assert(!xiaotai_mqtt_stop(mq));
        assert(xiaotai_mqtt_wake(mq)==XIAOTAI_ERR_INVALID_STATE);
    }
    xiaotai_mqtt_stats_t stats;
    xiaotai_mqtt_stats(mq,&stats);
    assert(stats.connects==2 && !stats.connected && stats.outbox_full==2 && stats.fragments==6);
    assert(!xiaotai_mqtt_destroy(mq));
    assert(!pthread_join(thread, NULL));
    close(server);
    puts("transport: HTTP capture/overflow, MQTT SUBACK, PUBACK, fragments, restart passed");
}
