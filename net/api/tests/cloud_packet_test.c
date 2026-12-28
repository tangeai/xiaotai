// SPDX-License-Identifier: MIT
/* Use the ordinary 3.0 HTTP fixture and real session worker. No socket or SDK. */
#include "xiaotai/cloud_service.h"
#include "xiaotai_http_host.h"
#include <assert.h>
#include <stdint.h>
#include <string.h>

void cloud_packet_end_on_send(void);
void cloud_packet_replay(xiaotai_cloud_service_session *s, xiaotai_cloud_service_access_ref stale,
                         bool inline_delivery);

bool __wrap_xiaotai_clock_synced(void)
{
    return true;
}
int64_t __wrap_xiaotai_clock_unix_ms(void)
{
    return 1700000000000LL;
}
uint32_t __wrap_xiaotai_random(void)
{
    return 0x12345678U;
}

static void respond(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *r)
{
    (void)ctx;
    const char *body = "{\"code\":200,\"data\":{\"peer_id\":\"peer\",\"token\":\"t\"}}";
    if (strstr(q->url, "/services")) {
        body =
            "{\"device-srv\":\"http://dev.test\",\"call-srv\":\"http://call.test\","
            "\"ai-srv\":\"http://ai.test\",\"tirtc-srv\":\"http://rtc.test\",\"mqtt-srv\":\"mqtt://broker.test\"}";
    } else if (strstr(q->url, "/device/token")) {
        body = "{\"code\":200,\"data\":{\"mqtt_token\":\"test\"}}";
    }
    r->body = (const uint8_t *)body;
    r->body_size = strlen(body);
    r->status = 200;
}

int main(int argc, char **argv)
{
    const bool inline_delivery = argc == 2 && !strcmp(argv[1], "inline");
    if (argc == 2 && !strcmp(argv[1], "send")) cloud_packet_end_on_send();
    else assert(argc == 1 || inline_delivery);
    xiaotai_http_host_set_responder(respond, NULL, true);
    const xiaotai_cloud_service_session_options opts = {
        .builtin_url = "http://srv.test/services",
        .http_ms = 2000,
        .bind_budget_ms = 5000,
        .cleanup_margin_ms = 1000,
    };
    xiaotai_cloud_service_session *s = NULL;
    assert(!xiaotai_cloud_service_session_create(&opts, &s));
    const xiaotai_cloud_service_login_fields login = {
        .identity = {.device_id = "test-device", .device_key = "fixture-key"},
        .fingerprint = "fp00112233445566",
    };
    assert(!xiaotai_cloud_service_session_login(s, &login, 1000));
    xiaotai_cloud_service_access stale;
    assert(!xiaotai_cloud_service_ai_access(s, &stale));
    cloud_packet_replay(s, stale.ref, inline_delivery);
    assert(!xiaotai_cloud_service_session_destroy(&s));
    xiaotai_http_host_set_responder(NULL, NULL, false);
    return 0;
}
