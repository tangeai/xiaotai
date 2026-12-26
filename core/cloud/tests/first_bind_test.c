// SPDX-License-Identifier: MIT
#include "first_bind.h"
#include "identity_binding_fixture.h"
#include "xiaotai/framework.h"
#include "xiaotai/identity.h"
#include "xiaotai/preferences.h"
#include "xiaotai/port/kv.h"
#include "xiaotai/port/os.h"
#include "xiaotai_kv_host.h"
#include "xiaotai_os_host.h"
#include "xiaotai_http_host.h"
#include "xiaotai_mqtt_host.h"
#include <assert.h>
#include <stdatomic.h>
#include <string.h>

typedef xiaotai_cloud_service_session Session;
typedef xiaotai_mqtt_t Client;
_Static_assert(sizeof(((first_credentials_t *)0)->device_id) == sizeof(((xiaotai_identity_t *)0)->device_id),
               "identity id capacity");
_Static_assert(sizeof(((first_credentials_t *)0)->device_key) == sizeof(((xiaotai_identity_t *)0)->device_key),
               "identity key capacity");
static Client *guest;
static atomic_uint opens, publishes, logins;
static atomic_bool reject_subscription;
static atomic_bool drop, disconnect_now, replay, busy_report, silence;
static atomic_uint reports;
static xiaotai_identity_layout_t layout;
static const char grant[] = "{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"fixture\",\"device_key\":\"test\"}}";
static const char *frame = grant;

bool __wrap_xiaotai_clock_synced(void) { return true; }

static void respond(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *r)
{
    (void)ctx;
    const char *body = "{\"device-srv\":\"http://dev.test\",\"call-srv\":\"http://call.test\","
                       "\"mqtt-srv\":\"mqtt://broker.test\"}";
    if (strstr(q->url, "/report")) reports++;
    if (strstr(q->url, "/report"))
        body = busy_report ? "{\"code\":40901}" : "{\"code\":200,\"data\":{\"code\":\"123456\",\"temp_client_id\":\"guest\",\"temp_token\":\"test\"}}";
    if (strstr(q->url, "/token")) {
        assert(xiaotai_identity_matches("fixture", "test"));
        logins++;
        body = "{\"code\":200,\"data\":{\"mqtt_token\":\"test\"}}";
    }
    r->body = (const uint8_t *)body;
    r->body_size = strlen(body);
    r->status = 200;
}

xiaotai_err_t __real_xiaotai_mqtt_create_with_options(const xiaotai_mqtt_config_t *,
    const xiaotai_mqtt_create_options_t *, Client **);
xiaotai_err_t __wrap_xiaotai_mqtt_create_with_options(const xiaotai_mqtt_config_t *c,
    const xiaotai_mqtt_create_options_t *o, Client **out)
{
    xiaotai_err_t e = __real_xiaotai_mqtt_create_with_options(c, o, out);
    if (!e) {
        opens++;
        guest = *out;
        uint8_t qos = reject_subscription ? 0 : 1;
        assert(!xiaotai_mqtt_host_suback(guest, true, &qos, 1));
    }
    return e;
}

xiaotai_err_t __real_xiaotai_mqtt_subscribe(Client *, const xiaotai_mqtt_topic_t *, size_t, int32_t *);
xiaotai_err_t __wrap_xiaotai_mqtt_subscribe(Client *c, const xiaotai_mqtt_topic_t *t, size_t n, int32_t *id)
{
    xiaotai_err_t e = __real_xiaotai_mqtt_subscribe(c, t, n, id);
    if (!replay) return e;
    size_t len = strlen(frame);
    assert(!xiaotai_mqtt_host_message(c, t->topic, frame, len, 1, 5, false, false, &len, 1));
    assert(!xiaotai_mqtt_host_flush(c, 500));
    return e;
}

xiaotai_err_t __real_xiaotai_mqtt_publish(Client *, const char *, const void *, size_t, uint8_t,
                                          xiaotai_mqtt_send_t, int32_t *);
xiaotai_err_t __wrap_xiaotai_mqtt_publish(Client *c, const char *topic, const void *data, size_t n, uint8_t qos,
                                          xiaotai_mqtt_send_t mode, int32_t *id)
{
    assert(xiaotai_identity_matches("fixture", "test"));
    /* A reset cannot interleave between the durable check and submission. */
    assert(xiaotai_identity_erase(NULL, NULL) == XIAOTAI_ERR_NO_MEM);
    publishes++;
    xiaotai_mqtt_host_puback(c, !drop && !disconnect_now);
    xiaotai_err_t e = __real_xiaotai_mqtt_publish(c, topic, data, n, qos, mode, id);
    if (disconnect_now) assert(!xiaotai_mqtt_host_disconnect(c));
    return e;
}

static atomic_bool stop_failed;
xiaotai_err_t __real_xiaotai_mqtt_wait_stopped(Client *, xiaotai_mqtt_stop_ticket_t, uint32_t);
xiaotai_err_t __wrap_xiaotai_mqtt_wait_stopped(Client *c, xiaotai_mqtt_stop_ticket_t ticket, uint32_t ms)
{
    xiaotai_err_t e = __real_xiaotai_mqtt_wait_stopped(c, ticket, ms);
    if (e == XIAOTAI_FAIL) stop_failed = true;
    return e;
}

/* Key operations of one save: three entries set, the obsolete "endpoint" and
 * the record of 2.x erased. */
#define SAVE_WRITES 5U

static unsigned commits(void)
{
    xiaotai_kv_host_counts_t counts;
    xiaotai_kv_host_counts(&counts);
    return counts.commits;
}

static atomic_bool reject_commit, bad_readback;
xiaotai_err_t __real_xiaotai_kv_backend_commit(uint32_t handle);
xiaotai_err_t __wrap_xiaotai_kv_backend_commit(uint32_t handle)
{
    if (reject_commit) return XIAOTAI_FAIL;
    return __real_xiaotai_kv_backend_commit(handle);
}

xiaotai_err_t __real_xiaotai_kv_get_str(const char *, const char *, char *, size_t, uint32_t);
xiaotai_err_t __wrap_xiaotai_kv_get_str(const char *space, const char *key, char *out, size_t cap, uint32_t ms)
{
    xiaotai_err_t err = __real_xiaotai_kv_get_str(space, key, out, cap, ms);
    if (!err && silence && !strcmp(key, "secret")) xiaotai_identity_reset();
    if (!err && bad_readback && !strcmp(key, "secret")) {
        assert(commits() == 1 && xiaotai_identity_state() == XIAOTAI_IDENTITY_ABSENT);
        out[0] ^= 1;
    }
    return err;
}

xiaotai_err_t __real_xiaotai_kv_get_blob_strict(const char *, const char *, void *, size_t *, uint32_t);
xiaotai_err_t __wrap_xiaotai_kv_get_blob_strict(const char *space, const char *key, void *out, size_t *size,
                                                uint32_t ms)
{
    xiaotai_err_t err = __real_xiaotai_kv_get_blob_strict(space, key, out, size, ms);
    if (!err && !strcmp(key, "identity")) {
        assert(*size == 322);
        if (bad_readback) ((unsigned char *)out)[65] ^= 1;
    }
    return err;
}

static void boot(bool bound)
{
    static const xiaotai_module_t module = {.name = "identity", .init = xiaotai_engine_identity_init};
    static const xiaotai_module_t *const modules[] = {&module};
    const xiaotai_framework_config_t fw = {.modules = modules, .module_count = 1};
    const xiaotai_identity_config_t config = {.layout = layout, .space = "fixture", .client_prefix = "unit"};
    xiaotai_framework_reset();
    xiaotai_preferences_reset();
    xiaotai_identity_reset();
    assert(!xiaotai_identity_configure(&config));
    assert(!xiaotai_framework_start(&fw));
    assert(xiaotai_identity_matches("fixture", "test") == bound);
}

static Session *session(void)
{
    Session *s = NULL;
    const xiaotai_cloud_service_session_options config = {
        .override_base = "http://base.test", .bind_budget_ms = 10000, .cleanup_margin_ms = 1000};
    assert(!xiaotai_cloud_service_session_create(&config, &s));
    return s;
}

static void release(first_bind_t *b)
{
    Session *s = b->session;
    for (int i = 0; i < 1000 && first_bind_close(b) == XIAOTAI_ERR_BUSY; i++) xiaotai_delay_ms(1);
    for (int i = 0; i < 1000 && s; i++) {
        if (xiaotai_cloud_service_session_destroy(&s)) xiaotai_delay_ms(1);
    }
    assert(!s);
}

static first_bind_t worker(void)
{
    return first_bind_init(identity_binding_fixture.read, identity_binding_fixture.install,
                           identity_binding_fixture.hold, identity_binding_fixture.release);
}

static first_bind_t start(void)
{
    first_bind_t b = worker();
    char code[16];
    assert(!first_bind_start(&b, session(), "fixture", code, sizeof code, 500));
    assert(!strcmp(code, "123456"));
    size_t len = strlen(frame);
    assert(!xiaotai_mqtt_host_message(guest, "device/guest/cmd", frame, len, 1, 5, false, false, &len, 1));
    /* A rejected frame can trigger immediate guest destruction. Callers wait
     * for the grant or terminal error through first_bind_receive(). */
    return b;
}

static void restart_login(void)
{
    boot(true);
    first_bind_t b = worker();
    Session *s = session();
    unsigned before = logins;
    assert(!first_bind_login(&b, s, "fixture", 500));
    assert(logins == before + 1 && b.delivery == XIAOTAI_CLOUD_SERVICE_NOT_SENT);
    assert(first_bind_close(&b) == XIAOTAI_ERR_INVALID_STATE);
    assert(!xiaotai_cloud_service_session_destroy(&s));
}

static void normal(bool already_saved, bool conflict)
{
    xiaotai_kv_host_clear();
    boot(false);
    unsigned prior = publishes;
    if (conflict)
        frame = "{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"different\",\"device_key\":\"test\"}}";
    first_bind_t b = start();
    assert(!first_bind_receive(&b, 500));
    frame = grant;
    assert(!commits() && publishes == prior);
    if (already_saved) {
        /* Another attempt completed while this grant awaited approval. */
        xiaotai_identity_t saved = {.device_id = "fixture", .device_key = "test"};
        assert(!identity_binding_fixture.install(saved.device_id, saved.device_key));
        xiaotai_identity_wipe(&saved, sizeof saved);
    }
    if (conflict) {
        assert(first_bind_save(&b, true) == XIAOTAI_ERR_INVALID_RESPONSE);
        assert(b.reason == XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH);
        assert(first_bind_confirm(&b, 500) == XIAOTAI_ERR_INVALID_STATE);
        assert(publishes == prior);
    } else {
        assert(!first_bind_save(&b, true) && commits() == 1 && publishes == prior);
        assert(first_bind_save(&b, true) == XIAOTAI_ERR_INVALID_STATE);
        assert(!first_bind_confirm(&b, 500));
        assert(b.delivery == XIAOTAI_CLOUD_SERVICE_BROKER_CONFIRMED);
        assert(first_bind_confirm(&b, 500) == XIAOTAI_ERR_INVALID_STATE);
        assert(first_bind_retry(&b, 500) == XIAOTAI_ERR_INVALID_STATE && publishes == prior + 1);
    }
    xiaotai_kv_host_counts_t counts;
    xiaotai_kv_host_counts(&counts);
    assert(counts.writes == SAVE_WRITES && counts.commits == 1);
    release(&b);
    restart_login();
}

static void recovery(bool pending, bool conflict)
{
    xiaotai_kv_host_clear();
    boot(false);
    first_bind_t b = start();
    assert(!first_bind_receive(&b, 500));
    unsigned prior = publishes, connections = opens;
    stop_failed = false;
    xiaotai_mqtt_host_fail_stop(guest, false);
    if (pending) {
        assert(!xiaotai_mqtt_host_disconnect(guest));
    } else {
        assert(!first_bind_save(&b, true));
        disconnect_now = true;
        assert(first_bind_confirm(&b, 500) == XIAOTAI_FAIL);
        disconnect_now = false;
        assert(b.delivery == XIAOTAI_CLOUD_SERVICE_UNKNOWN);
        prior++;
    }
    for (int i = 0; i < 1000 && !stop_failed; i++) xiaotai_delay_ms(1);
    assert(stop_failed);
    assert(first_bind_retry(&b, 500) == XIAOTAI_ERR_BUSY && opens == connections);
    if (!pending) assert(b.delivery == XIAOTAI_CLOUD_SERVICE_UNKNOWN);
    if (conflict) frame = "{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"fixture\",\"device_key\":\"other\"}}";
    replay = true;
    xiaotai_mqtt_host_allow_retry(guest);
    xiaotai_err_t e = XIAOTAI_ERR_BUSY;
    for (int i = 0; i < 1000 && e == XIAOTAI_ERR_BUSY; i++) {
        xiaotai_delay_ms(1);
        e = first_bind_retry(&b, 500);
    }
    replay = false;
    frame = grant;
    assert(opens == connections + 1);
    if (conflict) {
        assert(e == XIAOTAI_ERR_INVALID_RESPONSE && b.reason == XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH);
        assert(publishes == prior && b.delivery == XIAOTAI_CLOUD_SERVICE_UNKNOWN);
    } else {
        assert(!e);
        if (pending) {
            assert(!commits() && publishes == prior);
            assert(!first_bind_save(&b, true));
            assert(!first_bind_confirm(&b, 500));
        }
        assert(b.delivery == XIAOTAI_CLOUD_SERVICE_BROKER_CONFIRMED);
        assert(first_bind_retry(&b, 500) == XIAOTAI_ERR_INVALID_STATE && publishes == prior + 1);
    }
    assert(commits() == 1);
    release(&b);
    restart_login();
}

static atomic_int reload_result;
static void reloaded(xiaotai_err_t result, void *ctx)
{
    (void)ctx;
    reload_result = result;
}

static void partial_erase_reloaded(xiaotai_err_t result, void *ctx)
{
    const uint32_t before = *(const uint32_t *)ctx;
    assert(result == XIAOTAI_OK);
    assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_INCOMPLETE);
    assert(xiaotai_identity_generation() == before + 1U);
    xiaotai_identity_t unavailable;
    assert(xiaotai_identity_get(&unavailable) == XIAOTAI_ERR_NOT_FOUND);
    assert(!unavailable.device_id[0] && !unavailable.device_key[0]);
    reload_result = result;
}

static void partial_erase_reload(void)
{
    assert(!identity_binding_fixture.install("fixture", "test"));
    assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID);
    uint32_t before = xiaotai_identity_generation();
    /* STRINGS erases device_id before secret. The failed job itself must
     * leave RAM unchanged until the successful reload observes the loss. */
    xiaotai_kv_host_fail_key("secret", XIAOTAI_FAIL);
    reload_result = -99;
    assert(!xiaotai_identity_erase(reloaded, NULL) && !xiaotai_kv_flush(1000));
    assert(reload_result == XIAOTAI_FAIL && xiaotai_identity_generation() == before);
    assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID);
    xiaotai_kv_host_fail_key(NULL, XIAOTAI_OK);
    reload_result = -99;
    assert(!xiaotai_identity_reload(partial_erase_reloaded, &before));
    for (int i = 0; i < 1000 && reload_result == -99; ++i) xiaotai_delay_ms(1);
    assert(reload_result == XIAOTAI_OK);
    first_bind_t b = worker();
    Session *s = session();
    assert(first_bind_login(&b, s, "fixture", 500) == XIAOTAI_ERR_NOT_FOUND);
    assert(!logins && !publishes);
    assert(!xiaotai_cloud_service_session_destroy(&s));
}

static void wait_stop_failure(void)
{
    for (int i = 0; i < 1000 && !stop_failed; i++) xiaotai_delay_ms(1);
    assert(stop_failed);
}

/* The failed stop is a barrier after the service consumed the second frame.
 * It also keeps the host client alive until the assertion is complete. */
static void late_fault(first_bind_t *b, bool conflict, bool saved)
{
    if (saved) assert(!first_bind_save(b, true));
    const char *next = conflict ?
        "{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"other\",\"device_key\":\"test\"}}" :
        "{\"type\":\"auth_grant\"}";
    size_t size = strlen(next);
    xiaotai_mqtt_host_fail_stop(guest, false);
    assert(!xiaotai_mqtt_host_message(guest, "device/guest/cmd", next, size, 1, 8, false, false, &size, 1));
    wait_stop_failure();
    assert((saved ? first_bind_confirm(b, 500) : first_bind_save(b, true)) == XIAOTAI_ERR_INVALID_RESPONSE);
    assert(b->phase == FIRST_STOPPED);
    assert(b->reason == (conflict ? XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH :
                                    XIAOTAI_CLOUD_SERVICE_BIND_MALFORMED_GRANT));
    xiaotai_kv_host_counts_t counts;
    xiaotai_kv_host_counts(&counts);
    assert(counts.writes == (saved ? SAVE_WRITES : 0U) && commits() == (unsigned)saved && !publishes && opens == 1);
    xiaotai_mqtt_host_allow_retry(guest);
    release(b);
}

static void replay_fault(first_bind_t *b, bool saved, first_reason_t expected)
{
    if (saved) assert(!first_bind_save(b, true));
    xiaotai_mqtt_host_fail_stop(guest, false);
    assert(!xiaotai_mqtt_host_disconnect(guest));
    wait_stop_failure();
    reject_subscription = expected == XIAOTAI_CLOUD_SERVICE_BIND_SUBSCRIPTION_REJECTED;
    replay = !reject_subscription;
    frame = expected == XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH ?
        "{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"other\",\"device_key\":\"test\"}}" :
        "{\"type\":\"auth_grant\"}";
    xiaotai_mqtt_host_allow_retry(guest);
    xiaotai_err_t err = XIAOTAI_ERR_BUSY;
    for (int i = 0; i < 1000 && err == XIAOTAI_ERR_BUSY; ++i) {
        xiaotai_delay_ms(1);
        err = first_bind_retry(b, 500);
    }
    assert(err == XIAOTAI_ERR_INVALID_RESPONSE && b->phase == FIRST_STOPPED);
    assert(b->reason == expected);
    assert(first_bind_save(b, true) == XIAOTAI_ERR_INVALID_STATE);
    assert(first_bind_confirm(b, 500) == XIAOTAI_ERR_INVALID_STATE);
    assert(!publishes && commits() == (unsigned)saved && opens == 2);
    release(b);
    if (saved) restart_login();
}

static void revoked(first_bind_t *b, const char *name)
{
    assert(!first_bind_save(b, true));
    bool retry = !strcmp(name, "erased_retry");
    bool held = !strcmp(name, "erasing");
    bool failed = !strcmp(name, "erase_failed");
    bool read_error = !strcmp(name, "check_io");
    if (retry) {
        xiaotai_mqtt_host_fail_stop(guest, false);
        assert(!xiaotai_mqtt_host_disconnect(guest));
        wait_stop_failure();
        xiaotai_mqtt_host_allow_retry(guest);
        replay = true;
    }
    if (read_error) xiaotai_kv_host_fail_open_space("fixture", XIAOTAI_FAIL);
    else {
        if (held) xiaotai_kv_host_gate(false);
        reject_commit = failed;
        reload_result = -99;
        assert(!xiaotai_identity_erase_for_restart(reloaded, NULL));
        if (held) assert(xiaotai_kv_host_wait_held(500));
        else {
            assert(!xiaotai_kv_flush(1000));
            assert(reload_result == (failed ? XIAOTAI_FAIL : XIAOTAI_OK));
        }
    }
    assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID);
    xiaotai_err_t err = retry ? first_bind_retry(b, 500) : first_bind_confirm(b, 500);
    for (int i = 0; retry && i < 500 && err == XIAOTAI_ERR_BUSY; ++i) {
        xiaotai_delay_ms(1);
        err = first_bind_retry(b, 500);
    }
    assert(err != XIAOTAI_OK && !publishes && opens == 1);
    if (retry) assert(err == XIAOTAI_ERR_INVALID_STATE);
    if (held) {
        xiaotai_kv_host_gate(true);
        assert(!xiaotai_kv_flush(1000));
    }
    release(b);
    if (!failed && !read_error) {
        boot(false);
        assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_ABSENT);
    }
}

static void preserve_commit(first_bind_t *b)
{
    bad_readback = true;
    assert(first_bind_save(b, true) != XIAOTAI_OK && commits() == 1);
    bad_readback = false;
    xiaotai_identity_t other = {.device_id = "other", .device_key = "different"};
    xiaotai_kv_host_fail(XIAOTAI_FAIL);
    reload_result = -99;
    assert(!xiaotai_identity_save(&other, reloaded, NULL) && !xiaotai_kv_flush(1000));
    assert(reload_result == XIAOTAI_FAIL);
    xiaotai_kv_host_fail(XIAOTAI_OK);
    assert(identity_binding_fixture.install(other.device_id, other.device_key) == XIAOTAI_ERR_INVALID_RESPONSE);
    assert(commits() == 1 && !publishes);
    release(b);
    restart_login();
}

static void regression(const char *name)
{
    first_bind_t b = worker();
    char code[17];
    if (!strcmp(name, "unready")) {
        Session *s = session();
        assert(first_bind_start(&b, s, "fixture", code, sizeof code, 500) == XIAOTAI_ERR_INVALID_STATE);
        assert(!b.session && !reports && !opens && !publishes);
        assert(!xiaotai_cloud_service_session_destroy(&s));
        return;
    }
    bool record = !strcmp(name, "record");
    if (record || !strcmp(name, "committed_record")) layout = XIAOTAI_IDENTITY_LAYOUT_RECORD;
    boot(false);
    if (!strcmp(name, "partial_erase_reload")) { partial_erase_reload(); return; }
    if (!strcmp(name, "cache") || !strcmp(name, "empty") || !strcmp(name, "expired") ||
        !strcmp(name, "closed") || !strcmp(name, "changed")) {
        Session *s = session();
        xiaotai_cloud_service_report_fields report = {.fingerprint = "fixture"};
        if (strcmp(name, "empty")) assert(!xiaotai_cloud_service_bind_report(s, &report, 500));
        if (!strcmp(name, "closed")) assert(!xiaotai_cloud_service_bind_close(s));
        if (!strcmp(name, "expired")) xiaotai_os_host_advance_us(11000000);
        if (!strcmp(name, "cache")) xiaotai_os_host_advance_us(6000000);
        busy_report = true;
        const char *fp = !strcmp(name, "changed") ? "other" : "fixture";
        xiaotai_err_t err = first_bind_start(&b, s, fp, code, sizeof code, 500);
        if (!strcmp(name, "cache")) {
            assert(!err && b.session == s && opens == 1 && !strcmp(code, "123456"));
            xiaotai_os_host_advance_us(5000000);
            xiaotai_cloud_service_expiry expiry;
            assert(xiaotai_cloud_service_bind_code(s, code, sizeof code, &expiry) == XIAOTAI_ERR_INVALID_STATE);
            release(&b);
        } else {
            assert(err == XIAOTAI_ERR_INVALID_STATE && !b.session && !*code && !opens);
            assert(first_bind_close(&b) == XIAOTAI_ERR_INVALID_STATE);
            assert(!xiaotai_cloud_service_session_destroy(&s));
        }
        return;
    }
    if (!strcmp(name, "tails")) {
        xiaotai_identity_t a;
        memset(&a, 1, sizeof a);
        memcpy(a.device_id, "a", 2);
        memcpy(a.device_key, "b", 2);
        assert(!identity_binding_fixture.install(a.device_id, a.device_key));
        assert(!identity_binding_fixture.check("a", "b"));
        assert(identity_binding_fixture.check(NULL, "b") == XIAOTAI_ERR_INVALID_ARG);
        assert(identity_binding_fixture.check("a", "") == XIAOTAI_ERR_INVALID_ARG);
        xiaotai_kv_host_clear();
        boot(false);
        memset(&a, 'x', sizeof a);
        assert(identity_binding_fixture.install(a.device_id, a.device_key) == XIAOTAI_ERR_INVALID_SIZE);
        a.device_id[sizeof a.device_id - 1] = a.device_key[sizeof a.device_key - 1] = 0;
        assert(!identity_binding_fixture.install(a.device_id, a.device_key));
        a.device_id[sizeof a.device_id - 2]++;
        assert(identity_binding_fixture.check(a.device_id, a.device_key) == XIAOTAI_ERR_INVALID_RESPONSE);
        a.device_id[sizeof a.device_id - 2]--;
        a.device_key[sizeof a.device_key - 2]++;
        assert(identity_binding_fixture.check(a.device_id, a.device_key) == XIAOTAI_ERR_INVALID_RESPONSE);
        xiaotai_identity_wipe(&a, sizeof a);
        return;
    }
    b = start();
    if (!strcmp(name, "reentry")) {
        first_bind_t other = worker();
        assert(first_bind_start(&other, b.session, "fixture", code, sizeof code, 500) != XIAOTAI_OK);
        assert(!other.session && first_bind_close(&other) == XIAOTAI_ERR_INVALID_STATE);
    }
    if (!strcmp(name, "zero"))
        assert(first_bind_receive(&b, 0) == XIAOTAI_ERR_INVALID_ARG && b.phase == FIRST_WAITING);
    assert(!first_bind_receive(&b, 500));
    if (!strncmp(name, "erased_", 7) || !strcmp(name, "erasing") ||
        !strcmp(name, "erase_failed") || !strcmp(name, "check_io")) {
        revoked(&b, name);
        return;
    }
    if (!strncmp(name, "committed", 9)) {
        preserve_commit(&b);
        return;
    }
    if (!strncmp(name, "late_", 5) || !strcmp(name, "confirm_fault")) {
        late_fault(&b, !strcmp(name, "late_conflict"), !strcmp(name, "confirm_fault"));
        return;
    }
    if (!strcmp(name, "pending_rejected") || !strcmp(name, "rejected")) {
        replay_fault(&b, !strcmp(name, "rejected"), XIAOTAI_CLOUD_SERVICE_BIND_SUBSCRIPTION_REJECTED);
        return;
    }
    if (!strcmp(name, "malformed") || !strcmp(name, "saved_malformed")) {
        replay_fault(&b, !strcmp(name, "saved_malformed"), XIAOTAI_CLOUD_SERVICE_BIND_MALFORMED_GRANT);
        return;
    }
    if (!strcmp(name, "pending_conflict")) {
        replay_fault(&b, false, XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH);
        return;
    }
    if (!strcmp(name, "lost") || !strcmp(name, "candidate")) {
        if (!strcmp(name, "lost")) {
            assert(!first_bind_save(&b, true));
            assert(!xiaotai_identity_erase(NULL, NULL) && !xiaotai_kv_flush(1000));
        } else b.ref = (first_ref_t){0};
        assert(first_bind_retry(&b, 500) != XIAOTAI_OK && b.phase == FIRST_STOPPED && !publishes);
        release(&b);
        return;
    }
    if (!strcmp(name, "silent")) {
        silence = true;
        assert(first_bind_save(&b, true) == XIAOTAI_ERR_INVALID_STATE);
        xiaotai_identity_stats_t stats;
        xiaotai_identity_stats(&stats);
        assert(!stats.saves && !stats.save_failures && !stats.generation_advances && !publishes);
        release(&b);
        return;
    }
    if (!strcmp(name, "busy") || !strcmp(name, "async")) {
        xiaotai_identity_t prior = {.device_id = "prior", .device_key = "other"};
        reject_commit = true;
        xiaotai_kv_host_gate(false);
        assert(!xiaotai_identity_save(&prior, NULL, NULL) && xiaotai_kv_host_wait_held(500));
        if (!strcmp(name, "busy")) {
            assert(first_bind_save(&b, true) == XIAOTAI_ERR_BUSY && b.phase == FIRST_PENDING);
            assert(!commits() && !publishes);
        }
        xiaotai_kv_host_gate(true);
        assert(!xiaotai_kv_flush(1000));
        reject_commit = false;
    }
    if (!strncmp(name, "reload", 6)) {
        bool io = !strcmp(name, "reload_io");
        reject_commit = true;
        assert(identity_binding_fixture.install("prior", "other") != XIAOTAI_OK);
        reject_commit = false;
        reload_result = -99;
        if (io) xiaotai_kv_host_fail_open_space("fixture", XIAOTAI_ERR_TIMEOUT);
        assert(!xiaotai_identity_reload(reloaded, NULL));
        for (int i = 0; i < 1000 && reload_result == -99; ++i) xiaotai_delay_ms(1);
        assert(reload_result == (io ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_OK));
        xiaotai_kv_host_fail_open_space(NULL, XIAOTAI_OK);
        assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_ABSENT && !publishes && !commits());
        if (io) {
            /* An unread recovery record is not evidence of an empty store.
             * The old snapshot remains available but cannot authorize a write. */
            assert(identity_binding_fixture.install("prior", "other") == XIAOTAI_ERR_INVALID_STATE);
            assert(!publishes && !commits());
            reload_result = -99;
            assert(!xiaotai_identity_reload(reloaded, NULL));
            for (int i = 0; i < 1000 && reload_result == -99; ++i) xiaotai_delay_ms(1);
            assert(reload_result == XIAOTAI_OK);
        }
    }
    if (!strcmp(name, "dirty") || !strcmp(name, "erase") || record) {
        reject_commit = true;
        if (record) {
            assert(first_bind_save(&b, true) != XIAOTAI_OK && b.storage_failed && !publishes && !commits());
            release(&b);
            b = start();
            assert(!first_bind_receive(&b, 500));
        } else {
            assert(identity_binding_fixture.install("prior", "other") != XIAOTAI_OK);
        }
        reject_commit = false;
        if (!strcmp(name, "erase")) {
            assert(!xiaotai_identity_erase(NULL, NULL) && !xiaotai_kv_flush(1000));
            assert(!xiaotai_kv_set_str("fixture", "device_id", "prior", 1000));
            assert(!xiaotai_kv_set_str("fixture", "secret", "other", 1000));
            assert(first_bind_save(&b, true) == XIAOTAI_ERR_INVALID_RESPONSE && !publishes);
            release(&b);
            return;
        }
    }
    if (record) {
        bad_readback = true;
        assert(first_bind_save(&b, true) != XIAOTAI_OK && b.storage_failed && !publishes && commits() == 1);
        assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_ABSENT);
        bad_readback = false;
        release(&b);
        b = start();
        assert(!first_bind_receive(&b, 500));
    }
    assert(!first_bind_save(&b, true) && commits() == 1 && !publishes);
    assert(!first_bind_confirm(&b, 500) && publishes == 1);
    release(&b);
    restart_login();
    if (!record) {
        char legacy[65];
        assert(!xiaotai_kv_get_str("fixture", "client_id", legacy, sizeof legacy, 1000) && !legacy[0]);
    }
    uint8_t mac[6] = {0};
    char client[65];
    assert(!xiaotai_identity_client_id(mac, client, sizeof client) && !strcmp(client, "unit-000000000000"));
}

int main(int argc, char **argv)
{
    assert(!xiaotai_kv_init());
    xiaotai_http_host_set_responder(respond, NULL, true);
    xiaotai_kv_host_clear();
    if (argc == 2) {
        regression(argv[1]);
        xiaotai_framework_reset();
        return 0;
    }
    boot(false);
    first_bind_t disconnected = {0};
    char code[16];
    Session *s = session();
    assert(first_bind_start(&disconnected, s, "fixture", code, sizeof code, 500) == XIAOTAI_ERR_INVALID_STATE);
    first_bind_t missing_install = first_bind_init(identity_binding_fixture.read, NULL,
                           identity_binding_fixture.hold, identity_binding_fixture.release);
    assert(first_bind_start(&missing_install, s, "fixture", code, sizeof code, 500) == XIAOTAI_ERR_INVALID_STATE);
    assert(!opens && !commits() && !publishes);
    assert(!xiaotai_cloud_service_session_destroy(&s));
    frame = "{\"type\":\"auth_grant\"}";
    first_bind_t b = start();
    assert(first_bind_receive(&b, 500) == XIAOTAI_ERR_INVALID_RESPONSE);
    assert(b.reason == XIAOTAI_CLOUD_SERVICE_BIND_MALFORMED_GRANT);
    assert(!commits() && !publishes);
    release(&b);
    frame = grant;
    for (int fault = 0; fault < 6; fault++) {
        xiaotai_kv_host_clear();
        boot(false);
        b = start();
        assert(!first_bind_receive(&b, 500));
        assert(first_bind_confirm(&b, 500) == XIAOTAI_ERR_INVALID_STATE);
        if (fault == 1) xiaotai_kv_host_fail(XIAOTAI_FAIL);
        if (fault == 2) xiaotai_kv_host_fail_key("secret", XIAOTAI_FAIL);
        if (fault == 3) xiaotai_kv_host_fail_open_space("fixture", XIAOTAI_FAIL);
        reject_commit = fault == 4;
        bad_readback = fault == 5;
        assert(first_bind_save(&b, fault != 0) != XIAOTAI_OK);
        reject_commit = bad_readback = false;
        assert(b.storage_failed == (fault != 0));
        assert(!publishes && xiaotai_identity_state() != XIAOTAI_IDENTITY_VALID);
        assert(first_bind_confirm(&b, 500) == XIAOTAI_ERR_INVALID_STATE);
        release(&b);
        xiaotai_kv_host_fail(XIAOTAI_OK);
        xiaotai_kv_host_fail_key(NULL, XIAOTAI_OK);
        xiaotai_kv_host_fail_open_space(NULL, XIAOTAI_OK);
        b = start();
        assert(!first_bind_receive(&b, 500));
        assert(!first_bind_save(&b, true) && commits() == 1);
        release(&b); /* power loss before confirmation */
        restart_login();
        assert(!publishes);
    }
    xiaotai_kv_host_clear();
    boot(false);
    b = start();
    assert(!first_bind_receive(&b, 500));
    assert(!first_bind_save(&b, true) && commits() == 1 && !publishes);
    drop = true;
    assert(first_bind_confirm(&b, 100) == XIAOTAI_ERR_TIMEOUT);
    drop = false;
    assert(b.delivery == XIAOTAI_CLOUD_SERVICE_UNKNOWN && publishes == 1);
    assert(first_bind_confirm(&b, 500) == XIAOTAI_ERR_INVALID_STATE && publishes == 1);
    release(&b);
    restart_login();
    normal(false, false);
    normal(true, false);
    normal(true, true);
    recovery(true, false);
    recovery(false, false);
    recovery(false, true);
    xiaotai_framework_reset();
    return 0;
}
