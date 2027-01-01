// SPDX-License-Identifier: MIT
#include "xiaotai/cloud_service.h"
#include "xiaotai_http_host.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); abort(); } } while (0)

static bool synced;
static char report[256];

bool __wrap_xiaotai_clock_synced(void) { return synced; }
int64_t __wrap_xiaotai_clock_unix_ms(void) { return 1800000000250LL; }
int64_t __wrap_xiaotai_time_us(void) { return 1000000; }

static void respond(void *ctx, const xiaotai_http_host_request_t *req, xiaotai_http_host_reply_t *reply)
{
    (void)ctx;
    const char *body = strstr(req->url, "/services") ? "{\"device-srv\":\"http://device.test\"}" : report;
    reply->status = 200;
    reply->body = (const uint8_t *)body;
    reply->body_size = strlen(body);
}

int main(void)
{
    const xiaotai_cloud_service_session_options options = {
        .builtin_url = "http://discovery.test/services", .bind_budget_ms = 180000, .cleanup_margin_ms = 500};
    const xiaotai_cloud_service_report_fields fields = {.fingerprint = "fixture"};
    const struct {
        bool ready;
        const char *data;
        uint32_t ms;
        int64_t absolute;
    } cases[] = {
        {false, "\"expires_at\":1800000090,\"expires_in\":42", 42000, 0},
        {false, "\"exp\":1800000090,\"ttl\":1", 1000, 0},
        {false, "\"expires_at\":1800000090", 0, 0},
        {false, "\"expires_in\":0,\"ttl\":86400", 180000, 0},
        {false, "\"expires_in\":-1,\"ttl\":86401", 0, 0},
        {false, "\"expires_in\":9223372036854775808,\"ttl\":\"12\"", 0, 0},
        {true, "\"expires_at\":1800000090", 89750, 1800000090},
        {true, "\"expires_in\":86401,\"exp\":1800000600", 180000, 1800000600},
        {true, "\"expires_at\":1800000000,\"ttl\":10", 10000, 0},
        {true, "\"expires_at\":1800090000,\"expires_in\":12", 12000, 0},
        {true, "\"expires_at\":9223372036854775807", 0, 0},
        /* The token payload contains only exp = 1800000090. */
        {true, NULL, 89750, 1800000090},
        {false, NULL, 0, 0},
    };
    xiaotai_http_host_set_responder(respond, NULL, true);
    xiaotai_cloud_service_session *session = NULL;
    CHECK(!xiaotai_cloud_service_session_create(&options, &session));
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        synced = cases[i].ready;
        const char *data = cases[i].data;
        int n = snprintf(report, sizeof report,
                         "{\"code\":200,\"data\":{\"code\":\"123456\",\"temp_client_id\":\"guest\","
                         "\"temp_token\":\"%s\"%s%s}}",
                         data ? "test" : "a.eyJleHAiOjE4MDAwMDAwOTB9.b", data ? "," : "", data ? data : "");
        CHECK(n > 0 && (size_t)n < sizeof report);
        CHECK(!xiaotai_cloud_service_bind_report(session, &fields, 500));
        char code[16];
        xiaotai_cloud_service_expiry expiry;
        CHECK(!xiaotai_cloud_service_bind_code(session, code, sizeof code, &expiry));
        CHECK(!strcmp(code, "123456") && expiry.known == (cases[i].ms != 0));
        CHECK(expiry.remaining_ms == cases[i].ms && expiry.remaining_s == (cases[i].ms + 999) / 1000);
        CHECK(expiry.expires_at_unix_s == cases[i].absolute);
        CHECK(!xiaotai_cloud_service_bind_close(session));
    }
    CHECK(!xiaotai_cloud_service_session_destroy(&session));
    return 0;
}
