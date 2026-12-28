// SPDX-License-Identifier: MIT
/* A real framework queue, MQTT client and cloud service. Only a delivered
 * hint wakes the test worker standing in for the business layer. */
#include "xiaotai/cloud_service.h"
#include "xiaotai/framework.h"
#include "xiaotai/port/os.h"
#include "xiaotai_http_host.h"
#include "xiaotai_mqtt_host.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>

#define CS(name) xiaotai_cloud_service_##name
#define NOTIFY "device/sn_unit/notify"
#define CMD "device/sn_unit/cmd"
#define BRIEF "{\"type\":\"callers_update\",\"channel\":\"wx\",\"payload\":{}}"
#define DEVICE(action) "{\"type\":\"callers_update\",\"payload\":{\"action\":\"" action \
                       "\",\"contact_type\":\"device\",\"peer_id\":\"desk\",\"remark\":\"hint\"}}"
#define BOOK(rows) "{\"code\":200,\"data\":{\"contacts\":[" rows "]}}"
#define WX "{\"type\":\"voip\",\"device_id\":\"first\",\"remark\":\"Alice\"}"
#define DESK(name) "{\"type\":\"device\",\"device_id\":\"desk\",\"remark\":\"" name "\"}"

static xiaotai_mqtt_t *client;
static xiaotai_signal_t entered, release, drained, refresh, synced, unbound;
static atomic_uint failures, delivered, unbind_failures, unbinds;
static atomic_llong clock_ms;
static CS(contacts_updated) notice;
static const char *book;
static atomic_uint gets;

bool __wrap_xiaotai_clock_synced(void) { return true; }

int64_t __real_xiaotai_time_us(void);
int64_t __wrap_xiaotai_time_us(void)
{
    const int64_t ms = atomic_load(&clock_ms);
    return ms ? ms * 1000 : __real_xiaotai_time_us();
}

xiaotai_err_t __real_xiaotai_mqtt_create(const xiaotai_mqtt_config_t *, xiaotai_mqtt_t **);
xiaotai_err_t __wrap_xiaotai_mqtt_create(const xiaotai_mqtt_config_t *config, xiaotai_mqtt_t **out)
{
    xiaotai_err_t e = __real_xiaotai_mqtt_create(config, out);
    if (!e) client = *out;
    return e;
}

xiaotai_err_t __real_xiaotai_event_emit(const char *, const xiaotai_args_t *, const void *, size_t);
xiaotai_err_t __wrap_xiaotai_event_emit(const char *name, const xiaotai_args_t *args, const void *data, size_t n)
{
    xiaotai_err_t e = __real_xiaotai_event_emit(name, args, data, n);
    if (e == XIAOTAI_ERR_NO_MEM) {
        if (!strcmp(name, XIAOTAI_EVENT_CLOUD_SERVICE_CONTACTS_UPDATED)) ++failures;
        if (!strcmp(name, XIAOTAI_EVENT_CLOUD_SERVICE_UNBIND)) ++unbind_failures;
    }
    return e;
}

static void respond(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *r)
{
    (void)ctx;
    const char *json;
    if (strstr(q->url, "/services"))
        json = "{\"device-srv\":\"http://dev.test\",\"call-srv\":\"http://call.test\","
               "\"mqtt-srv\":\"mqtt://broker.test\",\"voip-srv\":\"http://voip.test\"}";
    else if (strstr(q->url, "/device/token"))
        json = "{\"code\":200,\"data\":{\"mqtt_token\":\"ticket\"}}";
    else if (!strcmp(q->url, "http://voip.test/v1/voip/device/call")) {
        char payload[1024] = {0};
        assert(q->method == XIAOTAI_HTTP_POST && q->body_size < sizeof payload);
        memcpy(payload, q->body, q->body_size);
        assert(strstr(payload, "\"wx_user_openid\":\"second\""));
        json = "{\"code\":200,\"data\":{\"call_id\":\"out\"}}";
    } else if (!strcmp(q->url, "http://voip.test/v1/voip/device/cancel")) {
        json = "{\"code\":200}";
    } else {
        assert(q->method == XIAOTAI_HTTP_GET && !strcmp(q->url, "http://call.test/v1/call/device/contacts"));
        assert(q->header_count == 1 && !strcmp(q->headers[0].value, "Bearer ticket"));
        ++gets;
        json = book;
    }
    r->status = 200;
    r->body = (const uint8_t *)json;
    r->body_size = strlen(json);
}

static void on_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!strcmp(event->name, XIAOTAI_EVENT_CLOUD_SERVICE_UNBIND)) {
        assert(delivered == 5); /* No contact retry stole the next free slot. */
        ++unbinds;
        xiaotai_signal_give(&unbound);
        return;
    }
    assert(event->size == sizeof notice);
    memcpy(&notice, event->data, sizeof notice);
    ++delivered;
    xiaotai_signal_give(&refresh);
}

static xiaotai_err_t subscribe(void)
{
    assert(!xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_UNBIND, on_event, NULL));
    return xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_CONTACTS_UPDATED, on_event, NULL);
}

static void hold_owner(void *ctx)
{
    (void)ctx;
    xiaotai_signal_give(&entered);
    assert(xiaotai_signal_take(&release, 5000));
}

static void queued(void *ctx)
{
    if (ctx) xiaotai_signal_give(ctx);
}

static void fill_queue(void)
{
    assert(!xiaotai_run(hold_owner, NULL));
    assert(xiaotai_signal_take(&entered, 3000));
    for (unsigned i = 0; i < 3; ++i) assert(!xiaotai_run(queued, NULL));
    assert(!xiaotai_run(queued, &drained));
    assert(xiaotai_run(queued, NULL) == XIAOTAI_ERR_NO_MEM);
}

static void drain_queue(void)
{
    xiaotai_signal_give(&release);
    assert(xiaotai_signal_take(&drained, 3000));
}

static void advance(unsigned ms)
{
    clock_ms += ms;
    assert(!xiaotai_mqtt_wake(client));
    assert(!xiaotai_mqtt_host_flush(client, 3000));
}

static void message(const char *topic, const char *json)
{
    const size_t cuts[] = {3, 7, strlen(json) - 10};
    assert(!xiaotai_mqtt_host_message(client, topic, json, strlen(json), 1, 8, false, false, cuts, 3));
    assert(!xiaotai_mqtt_host_flush(client, 3000));
}

static CS(wechat_ref) sync_book(CS(session) *s, const char *reply, const char *device, const char *wechat)
{
    assert(xiaotai_signal_take(&refresh, 3000));
    uint64_t online;
    assert(!CS(online_generation)(s, &online) && online && notice.online_generation == online);
    book = reply;
    CS(contact) items[2];
    CS(contact_stats) stats;
    assert(!CS(contacts)(s, items, 2, &stats));
    assert(gets == delivered && stats.wechat == 1 && stats.devices == (device != NULL));
    assert(stats.count == stats.wechat + stats.devices && !strcmp(items[0].name, wechat));
    if (device) assert(!strcmp(items[1].id, "desk") && !strcmp(items[1].name, device));
    CS(wechat_entry) entry;
    assert(!CS(wechat_contact_get)(s, 0, &entry) && !strcmp(entry.name, wechat));
    return entry.ref;
}

static void *contacts_worker(void *ctx)
{
    CS(session) *s = ctx;
    sync_book(s, BOOK(WX), NULL, "Alice");
    xiaotai_signal_give(&synced);
    sync_book(s, BOOK(WX "," DESK("Kitchen")), "Kitchen", "Alice");
    assert(notice.scope == XIAOTAI_CLOUD_SERVICE_CONTACTS_DEVICE);
    xiaotai_signal_give(&synced);
    sync_book(s, BOOK(WX "," DESK("Studio")), "Studio", "Alice");
    xiaotai_signal_give(&synced);
    CS(wechat_ref) old = sync_book(s, BOOK(WX), NULL, "Alice");
    xiaotai_signal_give(&synced);
    CS(wechat_ref) next = sync_book(s, BOOK("{\"type\":\"voip\",\"device_id\":\"second\",\"remark\":\"Bob\"}"),
                                    NULL, "Bob");
    assert(notice.scope == XIAOTAI_CLOUD_SERVICE_CONTACTS_ALL);
    assert(memcmp(&old, &next, sizeof old));
    assert(CS(voip_call_by_ref)(s, old, 0, 1) == XIAOTAI_ERR_INVALID_STATE);
    assert(!CS(voip_call_by_ref)(s, next, 0, 2));
    assert(!CS(voip_cancel)(s, 2));
    return NULL;
}

static void updates(CS(session) *s)
{
    pthread_t worker;
    assert(!pthread_create(&worker, NULL, contacts_worker, s));
    fill_queue();
    message(NOTIFY, "{\"type\":\"callers_update\"}");
    assert(failures && !delivered);
    drain_queue();
    assert(xiaotai_signal_take(&synced, 4000));
    message(NOTIFY, DEVICE("add"));
    assert(xiaotai_signal_take(&synced, 4000));
    message(NOTIFY, DEVICE("update"));
    assert(xiaotai_signal_take(&synced, 4000));
    message(NOTIFY, DEVICE("delete"));
    assert(xiaotai_signal_take(&synced, 4000));

    fill_queue();
    clock_ms = UINT32_MAX - 50U; /* First deadline crosses the 32-bit wrap. */
    const unsigned before = failures;
    for (unsigned i = 0; i < 12; ++i) message(NOTIFY, i % 2 ? BRIEF : DEVICE("update"));
    const unsigned delays[] = {100, 200, 400, 800, 1600, 1600};
    for (unsigned i = 0; i < sizeof delays / sizeof delays[0]; ++i) {
        advance(delays[i] - 1);
        message(NOTIFY, BRIEF);
        assert(failures == before + i + 1 && gets == 4);
        advance(1);
        assert(failures == before + i + 2);
    }
    drain_queue();
    advance(1600);
    assert(!pthread_join(worker, NULL));
    clock_ms = 0;
    assert(!xiaotai_signal_take(&refresh, 450) && gets == 5);
}

static void reconnect(void)
{
    assert(!xiaotai_mqtt_host_disconnect(client));
    assert(!xiaotai_mqtt_host_flush(client, 3000));
    xiaotai_mqtt_host_advance_ms(client, 60000);
    assert(!xiaotai_mqtt_host_flush(client, 3000));
}

static void lifecycle(CS(session) *s)
{
    fill_queue();
    message(NOTIFY, BRIEF);
    reconnect();
    drain_queue();
    assert(!xiaotai_signal_take(&refresh, 450));
    fill_queue();
    message(NOTIFY, BRIEF);
    assert(!CS(online_stop)(s));
    assert(!CS(online_start)(s, 3000));
    drain_queue();
    assert(!xiaotai_signal_take(&refresh, 450));
    fill_queue();
    message(NOTIFY, BRIEF);
    message(CMD, "{\"type\":\"unbind\"}");
    message(NOTIFY, "{\"type\":\"unbind\"}");
    assert(unbind_failures && !unbinds);
    drain_queue();
    assert(xiaotai_signal_take(&unbound, 3000));
    assert(unbinds == 1);
}

int main(void)
{
    const xiaotai_module_t module = {.name = "contacts", .init = subscribe};
    const xiaotai_module_t *modules[] = {&module};
    const xiaotai_framework_config_t config = {.modules = modules, .module_count = 1, .queue_depth = 4};
    assert(!xiaotai_signal_init(&entered) && !xiaotai_signal_init(&release) && !xiaotai_signal_init(&drained));
    assert(!xiaotai_signal_init(&refresh) && !xiaotai_signal_init(&synced) && !xiaotai_signal_init(&unbound));
    assert(!xiaotai_framework_start(&config));
    xiaotai_http_host_set_responder(respond, NULL, true);
    CS(session_options) opts = {.override_base = "http://base.test", .bind_budget_ms = 5000, .cleanup_margin_ms = 500};
    CS(login_fields) login = {.identity = {"unit", "key"}, .fingerprint = "mac"};
    CS(session) *s = NULL;
    assert(!CS(session_create)(&opts, &s) && !CS(session_login)(s, &login, 1000));
    assert(!CS(online_start)(s, 3000));
    updates(s);
    lifecycle(s);
    assert(!CS(online_stop)(s) && !CS(session_destroy)(&s));
    xiaotai_http_host_set_responder(NULL, NULL, false);
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&unbound);
    xiaotai_signal_deinit(&synced);
    xiaotai_signal_deinit(&refresh);
    xiaotai_signal_deinit(&drained);
    xiaotai_signal_deinit(&release);
    xiaotai_signal_deinit(&entered);
    return 0;
}
