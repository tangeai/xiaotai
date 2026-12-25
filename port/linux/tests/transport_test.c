// SPDX-License-Identifier: MIT
#include "xiaotai/port/http.h"
#include "xiaotai/port/mqtt.h"
#include "xiaotai/port/os.h"
#include <assert.h>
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
        assert(!line && !p->next);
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

int main(int argc, char **argv)
{
    assert(argc == 2);
    char url[100], type[64];
    snprintf(url, sizeof(url), "http://127.0.0.1:%s/echo", argv[1]);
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
    snprintf(url, sizeof(url), "mqtt://127.0.0.1:%s", argv[1]);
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
    puts("transport: HTTP capture/overflow, MQTT SUBACK, PUBACK, fragments, restart passed");
}
