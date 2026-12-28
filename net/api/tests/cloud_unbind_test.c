// SPDX-License-Identifier: MIT
#include "xiaotai/cloud_service.h"
#include "xiaotai/framework.h"
#include "../src/cloud_internal.h"
#include "xiaotai/cloud_recognition.h"
#include "xiaotai/port/os.h"
#include "xiaotai_http_host.h"
#include "xiaotai_mqtt_host.h"
#include <assert.h>
#include <stdatomic.h>
#include <string.h>

#define CS(name) xiaotai_cloud_service_##name
#define REVOKED XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND
#define GONE "{\"code\":6006}"
#define UNBIND "{\"type\":\"unbind\"}"
#define CMD "device/sn_unit/cmd"
#define NOTIFY "device/sn_unit/notify"

static const CS(login_fields) login = {.identity = {"unit", "key"}, .fingerprint = "mac"};
static const CS(profile_fields) profile = {.version = "3.0.0", .chip = "model", .board = "board"};
static int status, login_status;
static const char *body, *login_body, *authorization;
static unsigned logins, requests;
static bool timeout, renew_read, login_timeout;
static xiaotai_mqtt_t *client;
static xiaotai_mqtt_handler_t handler;
static void *receiver;
static atomic_uint attempts, delivered, updates;
static atomic_bool full;
static CS(connection) last;
static CS(session) *contended;
static presence_receiver_t receive;
static void *receive_ctx;

xiaotai_err_t __real_presence_create_receiver(const xiaotai_presence_config_t *, xiaotai_presence_t **,
                                               presence_receiver_t, void *, uint64_t);
xiaotai_err_t __wrap_presence_create_receiver(const xiaotai_presence_config_t *config, xiaotai_presence_t **out,
                                               presence_receiver_t callback, void *ctx, uint64_t online)
{
    receive = callback;
    receive_ctx = ctx;
    return __real_presence_create_receiver(config, out, callback, ctx, online);
}

bool __wrap_xiaotai_clock_synced(void) { return true; }

xiaotai_err_t __real_xiaotai_mqtt_create(const xiaotai_mqtt_config_t *, xiaotai_mqtt_t **);
xiaotai_err_t __wrap_xiaotai_mqtt_create(const xiaotai_mqtt_config_t *config, xiaotai_mqtt_t **out)
{
    handler = config->handler;
    receiver = config->ctx;
    xiaotai_err_t e = __real_xiaotai_mqtt_create(config, out);
    if (!e) client = *out;
    return e;
}

xiaotai_err_t __wrap_xiaotai_event_emit(const char *name, const xiaotai_args_t *args, const void *data, size_t n)
{
    assert(strcmp(name, "presence.signal"));
    if (!strcmp(name, XIAOTAI_EVENT_CLOUD_SERVICE_UNBIND)) {
        assert(!args && data && n == 16 && n == sizeof last);
        ++attempts;
        if (full) return XIAOTAI_ERR_NO_MEM;
        memcpy(&last, data, n);
        ++delivered;
    }
    if (!strcmp(name, XIAOTAI_EVENT_CLOUD_SERVICE_CONTACTS_UPDATED)) ++updates;
    return XIAOTAI_OK;
}

static const char *header(const xiaotai_http_host_request_t *q, const char *key)
{
    for (size_t i = 0; i < q->header_count; ++i)
        if (!strcmp(q->headers[i].name, key)) return q->headers[i].value;
    return "";
}

static void respond(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *r)
{
    (void)ctx;
    const char *json;
    if (strstr(q->url, "/services")) {
        r->status = 200;
        json = "{\"device-srv\":\"http://dev.test\",\"call-srv\":\"http://call.test\","
               "\"recognition-srv\":\"https://rec.test\","
               "\"mqtt-srv\":\"mqtt://broker.test\",\"ai-srv\":\"http://ai.test\"}";
    } else if (strstr(q->url, "/device/token")) {
        assert(q->method == XIAOTAI_HTTP_POST && !strcmp(header(q, "X-Device-Id"), "unit"));
        assert(!strcmp(header(q, "X-Mac"), "mac") && *header(q, "X-Signature") && !*header(q, "Authorization"));
        assert(++logins < 32);
        r->status = login_status;
        json = login_body;
        if (login_timeout) {
            r->fail_stage = XIAOTAI_HTTP_STAGE_RECEIVE;
            r->error = XIAOTAI_ERR_TIMEOUT;
        }
        if (renew_read) {
            renew_read = false;
            status = 200;
            authorization = "Bearer third";
            body = "{\"code\":200,\"data\":{\"contacts\":[]}}";
        }
    } else {
        assert(!strcmp(header(q, "Authorization"), authorization));
        ++requests;
        if (contended) {
            CS(connection) c = {1, 1};
            assert(CS(connection_snapshot)(contended, &c) == XIAOTAI_ERR_BUSY);
            assert(!c.online_generation && !c.connection_generation);
            contended = NULL;
        }
        r->status = status;
        json = body;
        if (timeout) {
            r->fail_stage = XIAOTAI_HTTP_STAGE_RECEIVE;
            r->error = XIAOTAI_ERR_TIMEOUT;
        }
    }
    r->body = (const uint8_t *)json;
    r->body_size = strlen(json);
}

static xiaotai_err_t recognize(CS(session) *s)
{
    xiaotai_cloud_recognition_request *request = NULL;
    static unsigned serial;
    const xiaotai_cloud_recognition_query query = {.id = {1, ++serial}, .op = XIAOTAI_RECOGNITION_CONFIG};
    assert(!xiaotai_cloud_recognition_open(s, &query, &request));
    xiaotai_err_t e = xiaotai_cloud_recognition_execute(request, NULL, 0, 1000);
    assert(!xiaotai_cloud_recognition_close(&request));
    return e;
}

static void http_cases(CS(session) *s)
{
    login_status = 410;
    login_body = GONE;
    assert(CS(session_login)(s, &login, 1000) == XIAOTAI_ERR_NOT_FOUND);
    assert(CS(session_login_with_client_id)(s, &login, "rtc", 1000) == XIAOTAI_ERR_NOT_FOUND);
    login_status = 200;
    login_body = "{\"code\":200,\"data\":{\"mqtt_token\":\"first\"}}";
    assert(!CS(session_login)(s, &login, 1000));
    authorization = "Bearer first";
    status = 410;
    body = GONE;
    CS(contact) item;
    CS(contact_stats) stats;
    CS(access) access;
    CS(room) room;
    assert(CS(profile)(s, &profile) == REVOKED);
    assert(CS(room_assignment)(s, &room) == REVOKED);
    assert(CS(call_reject)(s, "room") == REVOKED);
    assert(CS(contacts)(s, &item, 1, &stats) == REVOKED);
    assert(CS(ai_access)(s, &access) == REVOKED);
    assert(recognize(s) == REVOKED);
    timeout = true;
    assert(CS(profile)(s, &profile) == XIAOTAI_ERR_TIMEOUT);
    timeout = false;
    const int errors[] = {403, 404, 500, 503};
    for (unsigned i = 0; i < sizeof errors / sizeof *errors; ++i) {
        status = errors[i];
        assert(CS(profile)(s, &profile) == XIAOTAI_FAIL);
    }
    status = 410;
    body = "{\"code\":6007}";
    assert(CS(profile)(s, &profile) == XIAOTAI_FAIL && logins == 3);
    status = 401;
    body = GONE;
    login_body = GONE;
    const int renew[] = {401, 403, 404, 500, 503, 410};
    for (unsigned i = 0; i < sizeof renew / sizeof *renew; ++i) {
        login_status = renew[i];
        unsigned before = logins;
        assert(CS(profile)(s, &profile) == (renew[i] == 410 ? REVOKED : XIAOTAI_FAIL));
        assert(logins == before + 1);
    }
    assert(recognize(s) == REVOKED);
    login_body = "{\"code\":\"6006\"}";
    assert(CS(profile)(s, &profile) == XIAOTAI_FAIL);
    login_body = GONE;
    login_timeout = true;
    assert(CS(profile)(s, &profile) == XIAOTAI_ERR_TIMEOUT);
    login_timeout = false;
    login_status = 200;
    login_body = "{\"code\":200,\"data\":{\"mqtt_token\":\"bad token\"}}";
    assert(CS(profile)(s, &profile) == XIAOTAI_ERR_INVALID_RESPONSE);
    login_body = "{\"code\":200,\"data\":{\"mqtt_token\":\"second\"}}";
    /* A detached request may still carry the first ticket when a concurrent
     * request has already replaced it. Its late 401 must not renew again. */
    xiaotai_cloud_recognition_request *old = NULL;
    const xiaotai_cloud_recognition_query q = {.id = {2, 1}, .op = XIAOTAI_RECOGNITION_CONFIG};
    assert(!xiaotai_cloud_recognition_open(s, &q, &old));
    unsigned before = requests, tickets = logins;
    char id[64];
    assert(CS(call_request)(s, "peer", false, id, sizeof id) == XIAOTAI_FAIL);
    assert(!*id && requests == before + 1 && logins == tickets + 1);
    assert(xiaotai_cloud_recognition_execute(old, NULL, 0, 1000) == XIAOTAI_ERR_INVALID_STATE);
    assert(logins == tickets + 1 && !xiaotai_cloud_recognition_close(&old));
    authorization = "Bearer second";
    status = 200;
    body = "{\"code\":200,\"data\":null}";
    assert(!CS(room_assignment)(s, &room) && !room.assigned);
    status = 401;
    body = GONE;
    login_body = "{\"code\":200,\"data\":{\"mqtt_token\":\"third\"}}";
    renew_read = true;
    before = requests;
    tickets = logins;
    assert(!CS(contacts)(s, &item, 1, &stats) && !stats.count);
    assert(requests == before + 2 && logins == tickets + 1);
    status = 401;
    before = requests;
    tickets = logins;
    assert(CS(room_assignment)(s, &room) == XIAOTAI_FAIL);
    assert(requests == before + 2 && logins == tickets + 1);
}

static void flush(void) { assert(!xiaotai_mqtt_host_flush(client, 3000)); }

static void message(const char *topic, const char *json, bool retained)
{
    const size_t cuts[] = {2, 3, strlen(json) - 5};
    assert(!xiaotai_mqtt_host_message(client, topic, json, strlen(json), 1, 8, retained, false, cuts, 3));
    flush();
}

static CS(connection) snapshot(CS(session) *s)
{
    CS(connection) c;
    uint64_t online;
    assert(!CS(connection_snapshot)(s, &c) && c.online_generation && c.connection_generation);
    assert(!CS(online_generation)(s, &online) && c.online_generation == online);
    return c;
}

static void offline(CS(session) *s)
{
    CS(connection) c = {1, 1};
    assert(CS(connection_snapshot)(s, &c) == (s ? XIAOTAI_ERR_INVALID_STATE : XIAOTAI_ERR_INVALID_ARG));
    assert(!c.online_generation && !c.connection_generation);
}

static void reconnect(CS(session) *s)
{
    assert(!xiaotai_mqtt_host_disconnect(client));
    flush();
    offline(s);
    xiaotai_mqtt_host_advance_ms(client, 60000);
    flush();
}

static void mqtt_cases(CS(session) *s)
{
    offline(NULL);
    offline(s);
    assert(CS(connection_snapshot)(s, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(!CS(online_start)(s, 3000));
    CS(connection) a = snapshot(s);
    contended = s;
    status = 401;
    login_status = 200;
    login_body = "{\"code\":200,\"data\":{\"mqtt_token\":\"online\"}}";
    unsigned initial = logins, calls = requests;
    assert(CS(profile)(s, &profile) == XIAOTAI_FAIL && !contended);
    assert(logins == initial + 1 && requests == calls + 1);
    authorization = "Bearer online";
    status = 200;
    body = "{\"code\":200}";
    assert(!CS(profile)(s, &profile));
    CS(connection) after = snapshot(s);
    assert(!memcmp(&a, &after, sizeof a));
    const char *topics[] = {CMD, NOTIFY};
    for (unsigned i = 0; i < 2; ++i) {
        message(topics[i], UNBIND, true);
        message(topics[i], UNBIND "!", false);
        message(topics[i], UNBIND "\x01", false);
        message(topics[i], "{\"type\":\"unbind\",\"x\":\"\xff\"}", false);
        message(topics[i], "{\"type\":\"unbind\",\"x\":\"\\uD800\"}", false);
        message(topics[i], "{\"type\":\"unbind\",\"ty\\u0070e\":\"other\"}", false);
        message(topics[i], "{\"payload\":{\"type\":\"unbind\"}}", false);
        message(topics[i], "{\"type\":\"unbind\\u0000\"}", false);
        message(topics[i], "{\"type\":\"unbind\",\"x\":01}", false);
    }
    message(NOTIFY, "{\"type\":\"callers_update\"}", false);
    assert(updates == 1 && !attempts);
    message(CMD, UNBIND, false);
    message(NOTIFY, UNBIND, false);
    message(CMD, UNBIND, false);
    assert(delivered == 1 && attempts == 1 && !memcmp(&last, &a, sizeof a));

    xiaotai_mqtt_event_t part = {.kind = XIAOTAI_MQTT_DATA, .topic = NOTIFY, .topic_size = sizeof NOTIFY - 1,
                                 .data = (const uint8_t *)UNBIND, .size = 7, .total = sizeof UNBIND - 1};
    handler(receiver, &part);
    reconnect(s);
    CS(connection) b = snapshot(s);
    assert(b.online_generation == a.online_generation && b.connection_generation != a.connection_generation);
    presence_origin_t old = {a.online_generation, a.connection_generation};
    assert(!receive(receive_ctx, PRESENCE_UNBIND, (presence_origin_t){0, b.connection_generation}, NULL, 0));
    assert(!receive(receive_ctx, PRESENCE_UNBIND, (presence_origin_t){b.online_generation, 0}, NULL, 0));
    assert(!receive(receive_ctx, PRESENCE_UNBIND, old, NULL, 0));
    part.offset = 7;
    part.data += 7;
    part.size = part.total - 7;
    handler(receiver, &part);
    assert(attempts == 1);
    full = true;
    message(NOTIFY, "{\"ty\\u0070e\":\"unb\\u0069nd\"}", false);
    assert(attempts >= 2 && delivered == 1);
    full = false;
    for (unsigned i = 0; i < 300 && delivered == 1; ++i) xiaotai_delay_ms(10);
    assert(delivered == 2 && !memcmp(&last, &b, sizeof b));
    reconnect(s);
    full = true;
    unsigned before = attempts;
    message(CMD, UNBIND, false);
    assert(attempts > before);
    reconnect(s);
    full = false;
    xiaotai_delay_ms(250);
    assert(delivered == 2);
    assert(!CS(online_stop)(s));
    offline(s);
    assert(!CS(online_start)(s, 3000));
    assert(snapshot(s).online_generation != a.online_generation);
    assert(!receive(receive_ctx, PRESENCE_UNBIND, old, NULL, 0));
    assert(delivered == 2);
    /* Recognition is streaming even if the frame cannot fit in the command buffer. */
    char large[5000];
    memset(large, ' ', sizeof large);
    memcpy(large, UNBIND, sizeof UNBIND - 1);
    large[sizeof large - 1] = 0;
    assert(!xiaotai_mqtt_host_message(client, CMD, large, sizeof large - 1,
                                      1, 9, false, false, NULL, 0));
    flush();
    assert(delivered == 3 && last.online_generation != a.online_generation);
    assert(!CS(online_stop)(s));
}

int main(void)
{
    CS(session_options) opts = {.override_base = "http://base.test", .bind_budget_ms = 5000, .cleanup_margin_ms = 500};
    CS(session) *s = NULL;
    xiaotai_http_host_set_responder(respond, NULL, true);
    assert(!CS(session_create)(&opts, &s));
    http_cases(s);
    mqtt_cases(s);
    assert(!CS(session_destroy)(&s));
    xiaotai_http_host_set_responder(NULL, NULL, false);
    return 0;
}
