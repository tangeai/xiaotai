// SPDX-License-Identifier: MIT
#include "xiaotai/cloud_service.h"
#include "xiaotai_http_host.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); abort(); } } while (0)
#define CS(name) xiaotai_cloud_service_##name

bool __wrap_xiaotai_clock_synced(void) { return true; }

static int status = 200;
static const char *body;
static xiaotai_err_t fault;
static unsigned requests;

static void respond(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *r)
{
    (void)ctx;
    const char *json;
    if (strstr(q->url, "/services"))
        json = "{\"device-srv\":\"http://device.test\",\"call-srv\":\"http://call.test\",\"ai-srv\":\"http://ai.test\"}";
    else if (strstr(q->url, "/device/token"))
        json = "{\"code\":200,\"data\":{\"mqtt_token\":\"test\"}}";
    else {
        ++requests;
        json = body;
        r->status = status;
        if (fault) {
            r->fail_stage = XIAOTAI_HTTP_STAGE_RECEIVE;
            r->error = fault;
        }
    }
    r->body = (const uint8_t *)json;
    r->body_size = strlen(json);
}

static void check_end(CS(session) *s)
{
    body = "{\"code\":40400}";
    CHECK(!CS(call_hangup)(s, "room"));
    CHECK(!CS(call_cancel)(s, "room"));
    CHECK(!CS(call_reject)(s, "room"));
    CHECK(requests == 3);
    char room[64];
    CHECK(CS(call_request)(s, "peer", false, room, sizeof room) == XIAOTAI_FAIL);
    CS(access) access;
    CHECK(CS(call_info)(s, "peer", "room", &access) == XIAOTAI_FAIL);
    status = 503;
    CHECK(CS(call_hangup)(s, "room") == XIAOTAI_FAIL);
    status = 401;
    CHECK(CS(call_hangup)(s, "room") == XIAOTAI_FAIL);
    status = 200;
    fault = XIAOTAI_ERR_TIMEOUT;
    CHECK(CS(call_hangup)(s, "room") == XIAOTAI_ERR_TIMEOUT);
    fault = XIAOTAI_FAIL;
    CHECK(CS(call_hangup)(s, "room") == XIAOTAI_FAIL);
    fault = XIAOTAI_OK;
    body = "{\"code\":403}";
    CHECK(CS(call_hangup)(s, "room") == XIAOTAI_FAIL);
    body = "{\"code\":40400,\"code\":403}";
    CHECK(CS(call_hangup)(s, "room") == XIAOTAI_ERR_INVALID_RESPONSE);
}

static void check_access(CS(session) *s)
{
    CS(access) access;
    body = "{\"code\":-1}";
    CHECK(CS(ai_access)(s, &access) == XIAOTAI_FAIL && !access.ref.opaque[0]);
    fault = XIAOTAI_FAIL;
    CHECK(CS(ai_access)(s, &access) == XIAOTAI_FAIL);
    fault = XIAOTAI_ERR_TIMEOUT;
    CHECK(CS(ai_access)(s, &access) == XIAOTAI_ERR_TIMEOUT);
    fault = XIAOTAI_OK;
    const unsigned before = requests;
    status = 503;
    CHECK(CS(ai_access)(s, &access) == XIAOTAI_ERR_INVALID_RESPONSE);
    status = 401;
    CHECK(CS(ai_access)(s, &access) == XIAOTAI_ERR_NOT_ALLOWED);
    status = 403;
    CHECK(CS(ai_access)(s, &access) == XIAOTAI_ERR_NOT_ALLOWED);
    status = 200;
    body = "{\"code\":403}";
    CHECK(CS(ai_access)(s, &access) == XIAOTAI_ERR_NOT_ALLOWED);
    body = "{\"code\":40400}";
    CHECK(CS(ai_access)(s, &access) == XIAOTAI_ERR_NOT_ALLOWED);
    body = "{\"code\":200}";
    CHECK(CS(ai_access)(s, &access) == XIAOTAI_ERR_INVALID_RESPONSE);
    status = 410;
    body = "{\"code\":6006}";
    CHECK(CS(ai_access)(s, &access) == XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND);
    CHECK(requests == before + 7 && !access.ref.opaque[0]);
}

int main(int argc, char **argv)
{
    CS(session) *s = NULL;
    const CS(session_options) options = {
        .override_base = "http://base.test", .bind_budget_ms = 5000, .cleanup_margin_ms = 500};
    const CS(login_fields) login = {.identity = {"unit", "key"}, .fingerprint = "test"};
    xiaotai_http_host_set_responder(respond, NULL, false);
    CHECK(!CS(session_create)(&options, &s));
    CHECK(!CS(session_login)(s, &login, 1000));
    if (argc == 1) check_end(s);
    else {
        CHECK(!strcmp(argv[1], "access"));
        check_access(s);
    }
    CHECK(!CS(session_destroy)(&s));
    return 0;
}
