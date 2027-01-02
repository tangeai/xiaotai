// SPDX-License-Identifier: MIT
/* Replay the public online service with host MQTT and a loopback listener. */
#include "xiaotai/cloud_service.h"
#include "xiaotai/framework.h"
#include "xiaotai/json.h"
#include "xiaotai/port/os.h"
#include "xiaotai/rtc_tirtc.h"
#include "xiaotai_http_host.h"
#include "xiaotai_mqtt_host.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); abort(); } } while (0)
#define CS(x) xiaotai_cloud_service_##x
#define RTC(x) XIAOTAI_CLOUD_SERVICE_RTC_##x
#ifndef TEST_VIEW_DISABLED
#define TEST_VIEW_DISABLED 0
#endif
#define CMD "device/sn_unit/cmd"
#define HEAD "{\"type\":\"watch_revoke\","
#define STAMP HEAD "\"reason\":\"unbound\",\"revoked_at\":"
static xiaotai_mqtt_t *client;
static xiaotai_rtc_upcalls_t up;
static xiaotai_signal_t connected, closed, delivered;
static atomic_uint attempts, polls;
static atomic_bool reject_once;
static uint64_t generation;
static enum { OMIT, CLEAR, AUDIO, VIDEO } profile;

bool __wrap_xiaotai_clock_synced(void) { return true; }
xiaotai_err_t __real_xiaotai_mqtt_create(const xiaotai_mqtt_config_t *, xiaotai_mqtt_t **);
xiaotai_err_t __wrap_xiaotai_mqtt_create(const xiaotai_mqtt_config_t *cfg, xiaotai_mqtt_t **out)
{
    xiaotai_err_t err = __real_xiaotai_mqtt_create(cfg, out);
    if (!err) client = *out;
    return err;
}

xiaotai_err_t __real_xiaotai_event_emit(const char *, const xiaotai_args_t *, const void *, size_t);
xiaotai_err_t __wrap_xiaotai_event_emit(const char *name, const xiaotai_args_t *args, const void *data, size_t size)
{
    CHECK(strcmp(name, XIAOTAI_EVENT_CLOUD_SERVICE_UNBIND) && strcmp(name, "presence.frame"));
    if (!strcmp(name, "cloud.service.view_stop")) {
        ++attempts;
        if (atomic_exchange(&reject_once, false)) return XIAOTAI_ERR_NO_MEM;
    }
    return __real_xiaotai_event_emit(name, args, data, size);
}

static void respond(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *r)
{
    (void)ctx;
    const char *body = "{\"code\":200}";
    if (strstr(q->url, "/services"))
        body = "{\"device-srv\":\"http://dev.test\",\"mqtt-srv\":\"mqtt://broker.test\",\"tirtc\":\"http://rtc.test\"}";
    else if (strstr(q->url, "/device/token"))
        body = "{\"code\":200,\"data\":{\"mqtt_token\":\"test\"}}";
    else {
        CHECK(q->method == XIAOTAI_HTTP_POST && !strcmp(q->url, "http://dev.test/v1/device/profile"));
        xiaotai_json_doc_t doc;
        xiaotai_json_token_t tokens[96];
        size_t count;
        CHECK(!xiaotai_json_parse((const char *)q->body, q->body_size, tokens, 96, &count, &doc));
        int profiles = xiaotai_json_get(&doc, 0, "profiles");
        int stream = xiaotai_json_get(&doc, profiles, "stream");
        CHECK((stream >= 0) == (profile != OMIT));
        if (profile == CLEAR) CHECK(tokens[stream].children == 0);
        if (profile == AUDIO) CHECK(xiaotai_json_get(&doc, stream, "up_audio_streamid") >= 0);
        int flag = xiaotai_json_get(&doc, stream, "watch_revoke_v1");
        CHECK(profile == VIDEO ? flag >= 0 && tokens[flag].type == XIAOTAI_JSON_TRUE : flag < 0);
        CHECK(xiaotai_json_get(&doc, xiaotai_json_get(&doc, profiles, "call"), "watch_revoke_v1") < 0);
    }
    r->status = 200;
    r->body = (const uint8_t *)body;
    r->body_size = strlen(body);
}

static void profiles(CS(session) *s)
{
    CS(profile_fields) f = {.version = "3.0.0", .chip = "generic", .board = "fixture",
        .call = {.op = XIAOTAI_CLOUD_SERVICE_PROFILE_REPLACE, .up_audio = XIAOTAI_CLOUD_SERVICE_CODEC_PCMA}};
    CHECK(!CS(profile)(s, &f));
    if (TEST_VIEW_DISABLED) {
        f.stream = f.call;
        f.stream.up_video = XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG;
        CHECK(!CS(profile)(s, &f));
        return;
    }
    profile = CLEAR;
    f.stream.op = XIAOTAI_CLOUD_SERVICE_PROFILE_CLEAR;
    CHECK(!CS(profile)(s, &f));
    profile = AUDIO;
    f.stream = f.call;
    CHECK(!CS(profile)(s, &f));
    profile = VIDEO;
    f.stream.up_video = XIAOTAI_CLOUD_SERVICE_CODEC_H264;
    CHECK(!CS(profile)(s, &f));
}

static void event(const xiaotai_event_t *e, void *ctx)
{
    (void)ctx;
    if (!strcmp(e->name, "cloud.service.view_stop")) {
        uint64_t rtc;
        CHECK(e->size == sizeof rtc && e->data);
        memcpy(&rtc, e->data, sizeof rtc);
        CHECK(rtc == generation);
        xiaotai_signal_give(&delivered);
    } else {
        const CS(rtc_event) *ev = e->data;
        CHECK(ev->generation == generation && !ev->result);
        if (ev->state == RTC(CONNECTED)) xiaotai_signal_give(&connected);
        if (ev->state == RTC(CLOSED)) xiaotai_signal_give(&closed);
    }
}

static xiaotai_err_t subscribe(void)
{
    CHECK(!xiaotai_event_subscribe("cloud.service.view_stop", event, NULL));
    return xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC, event, NULL);
}

static xiaotai_err_t start(void *ctx, const xiaotai_rtc_start_t *opts, const xiaotai_rtc_upcalls_t *cb, int *detail)
{
    (void)ctx; (void)opts; (void)detail;
    up = *cb;
    up.on_system(up.ctx, XIAOTAI_RTC_SYSTEM_STARTED, 0);
    up.on_inbound(up.ctx, 7);
    return XIAOTAI_OK;
}

static unsigned poll_backend(void *ctx) { (void)ctx; ++polls; return 0; }
static xiaotai_err_t stop(void *ctx, int *detail)
{
    (void)ctx; (void)detail;
    up.on_system(up.ctx, XIAOTAI_RTC_SYSTEM_STOPPED, 0);
    return XIAOTAI_OK;
}
static void uninit(void *ctx) { (void)ctx; }

xiaotai_rtc_backend_t xiaotai_rtc_tirtc(const xiaotai_rtc_tirtc_config_t *cfg)
{
    CHECK(cfg->accept_inbound);
    static const xiaotai_rtc_backend_ops_t ops = {.start = start, .poll = poll_backend, .stop = stop, .uninit = uninit};
    return (xiaotai_rtc_backend_t){.ops = &ops};
}

static void message(const char *topic, const char *json, bool retained)
{
    const size_t cuts[] = {3, strlen(json) - 3};
    CHECK(!xiaotai_mqtt_host_message(client, topic, json, strlen(json), 1, 8, retained, false, cuts, 2));
    CHECK(!xiaotai_mqtt_host_flush(client, 3000));
}

static void replay(CS(session) *s)
{
    static const char *const valid[] = {
        HEAD "\"reason\":\"share_revoked\",\"revoked_at\":1798800000}", HEAD "\"reason\":\"share_left\"}",
        HEAD "\"reason\":\"unbound\"}", HEAD "\"reason\":\"account_disabled\"}"};
    static const char *const invalid[] = {
        HEAD "\"reason\":\"unknown\"}", HEAD "\"reason\":1}", HEAD "\"reason\":null}", HEAD "\"x\":1}",
        HEAD "\"reason\":\"share_left\"", HEAD "\"reason\":\"share_left\\u0000x\"}",
        HEAD "\"reason\":\"unbound\",\"reason\":\"share_left\"}", HEAD "\"type\":\"watch_revoke\",\"reason\":\"unbound\"}",
        "{\"type\":\"watch_revoke\\u0000x\",\"reason\":\"unbound\"}", STAMP "-1}", STAMP "1.2}",
        STAMP "\"1\"}", STAMP "1,\"revoked_at\":2}", STAMP "18446744073709551616}"};
    CHECK(!CS(online_start)(s, 3000));
    for (unsigned i = 0; i < sizeof valid / sizeof *valid; ++i) {
        message(CMD, valid[i], false);
        generation = UINT64_C(0x100000001) + i;
        CHECK(!CS(rtc_start)(s, RTC(LISTEN), generation));
        CHECK(xiaotai_signal_take(&connected, 2000));
        message("device/sn_unit/notify", valid[i], false);
        message(CMD, valid[i], true);
        for (unsigned j = 0; j < sizeof invalid / sizeof *invalid; ++j) message(CMD, invalid[j], false);
        const unsigned barrier = polls + 2;
        for (unsigned n = 0; n < 2000 && polls < barrier; ++n) xiaotai_delay_ms(1);
        CHECK(polls >= barrier && attempts == i * 2);
        reject_once = true;
        message(CMD, valid[i], false);
        CHECK(xiaotai_signal_take(&delivered, 2000) && attempts == (i + 1) * 2);
        CHECK(CS(rtc_start)(s, RTC(IDLE), generation) == XIAOTAI_ERR_BUSY);
        CHECK(xiaotai_signal_take(&closed, 2000));
        CHECK(!CS(rtc_start)(s, RTC(IDLE), generation));
    }
    CHECK(!CS(online_stop)(s));
}

int main(int argc, char **argv)
{
    (void)argv;
    const xiaotai_module_t module = {.name = "cloud", .init = subscribe};
    const xiaotai_module_t *modules[] = {&module};
    const xiaotai_framework_config_t config = {.modules = modules, .module_count = 1};
    CHECK(!xiaotai_signal_init(&connected) && !xiaotai_signal_init(&closed) && !xiaotai_signal_init(&delivered));
    CHECK(!xiaotai_framework_start(&config));
    xiaotai_http_host_set_responder(respond, NULL, true);
    const CS(session_options) opts = {.override_base = "http://base.test", .bind_budget_ms = 5000, .cleanup_margin_ms = 500};
    const CS(login_fields) login = {.identity = {"unit", "key"}, .fingerprint = "mac"};
    CS(session) *s = NULL;
    CHECK(!CS(session_create)(&opts, &s) && !CS(session_login)(s, &login, 1000));
    if (argc == 1 && !TEST_VIEW_DISABLED) replay(s);
    else profiles(s);
    CHECK(!CS(session_destroy)(&s));
    xiaotai_http_host_set_responder(NULL, NULL, false);
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&connected);
    xiaotai_signal_deinit(&closed);
    xiaotai_signal_deinit(&delivered);
    return 0;
}
