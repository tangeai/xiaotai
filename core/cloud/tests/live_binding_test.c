// SPDX-License-Identifier: MIT
#undef NDEBUG
/* Production first-binding regression test (#152, #311) exercising
 * xiaotai_live_first_bind_start() with the real cloud_service.h + first_bind.c
 * + core/identity first_identity storage hooks:
 * - default mode (XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM == 0): WAITING -> SAVING ->
 *   BOUND + receipt without ever publishing PENDING_CONFIRM or blocking on local
 *   key/touch input, including SAVE_FAILED/retry, WAITING cancel, UNKNOWN/NOT_SENT
 *   receipt recovery, and reboot login
 * - opt-in mode (require_local_confirm = true): WAITING -> PENDING_CONFIRM ->
 *   ONLY local BIND_CONFIRM -> SAVING -> BOUND, external confirmation rejected
 *   with NOT_ALLOWED, local BIND_CANCEL in WAITING and PENDING_CONFIRM closes
 *   without saving/ack, and retry/reboot/reset safety invariants preserved. */
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "identity_binding_fixture.h"
#include "live_binding.h"
#include "xiaotai/framework.h"
#include "xiaotai/identity.h"
#include "xiaotai/port/kv.h"
#include "xiaotai/port/os.h"
#include "xiaotai/preferences.h"
#include "xiaotai_http_host.h"
#include "xiaotai_kv_host.h"
#include "xiaotai_mqtt_host.h"

typedef xiaotai_cloud_service_session Session;
typedef xiaotai_mqtt_t Client;

static atomic_uint g_opens, g_publishes, g_logins, g_reports;
static atomic_uint g_live_bind_task_creates;
static atomic_bool g_drop_puback, g_reject_commit, g_bad_readback, g_send_grant, g_block_report;
static atomic_bool g_hold_bind_close_busy;
static atomic_uint g_bind_close_calls;
static _Thread_local bool closing;
static _Thread_local bool t_track_sync;
static atomic_uint g_sync_mutex_inits, g_sync_mutex_deinits, g_sync_sig_inits, g_sync_sig_deinits;
static atomic_int g_sync_fail_mutex_on, g_sync_fail_sig_on;
static atomic_bool g_sync_hold_mutex_init;
static xiaotai_signal_t g_sync_init_entered, g_sync_init_release;
static atomic_bool stretch_close;
static atomic_bool g_pause_close_backoff, g_pause_worker_idle;
static xiaotai_signal_t g_close_backoff_entered, g_close_backoff_release;
static xiaotai_signal_t g_worker_idle_entered, g_worker_idle_release;
static xiaotai_signal_t backoff;
void __real_xiaotai_delay_ms(uint32_t);
void __wrap_xiaotai_delay_ms(uint32_t ms)
{
    assert(!closing || ms != 10);
    __real_xiaotai_delay_ms(ms);
}

bool __real_xiaotai_signal_take(xiaotai_signal_t *, uint32_t);
bool __wrap_xiaotai_signal_take(xiaotai_signal_t *sig, uint32_t ms)
{
    if (closing && ms == 20U && atomic_exchange(&g_pause_close_backoff, false)) {
        xiaotai_signal_give(&g_close_backoff_entered);
        assert(__real_xiaotai_signal_take(&g_close_backoff_release, 3000U));
        return __real_xiaotai_signal_take(sig, 0U);
    }
    if (ms == 50U && atomic_exchange(&g_pause_worker_idle, false)) {
        xiaotai_signal_give(&g_worker_idle_entered);
        assert(__real_xiaotai_signal_take(&g_worker_idle_release, 3000U));
        return __real_xiaotai_signal_take(sig, 0U);
    }
    if (closing && atomic_exchange(&stretch_close, false)) {
        (void)__real_xiaotai_signal_take(sig, 0);
        xiaotai_signal_give(&backoff);
        assert(__real_xiaotai_signal_take(sig, 3000));
        return true;
    }
    return __real_xiaotai_signal_take(sig, ms);
}
static atomic_int g_publish_err;
static atomic_bool g_saw_pending_confirm, g_saw_saving;
static atomic_uint g_last_bind_reason, g_state_events, g_expiry_events;
static xiaotai_signal_t g_settled, g_report_entered, g_report_release;
static xiaotai_signal_t g_login_entered, g_login_release;
static xiaotai_signal_t g_load_entered, g_load_release;
static atomic_int g_spy_load_mode;
static atomic_bool g_spy_load_block;
static atomic_uint g_spy_login_calls;
static atomic_bool g_spy_login_block, g_spy_login_fake_ok;
static atomic_uint g_confirm_calls;
static atomic_int g_confirm_busy_left;

static xiaotai_err_t spy_confirm_busy(first_session_t *s, first_ref_t ref, uint32_t ms,
                                      first_delivery_t *out, first_reason_t *reason)
{
    atomic_fetch_add(&g_confirm_calls, 1U);
    if (atomic_load(&g_confirm_busy_left) > 0 && atomic_fetch_sub(&g_confirm_busy_left, 1) > 0) {
        if (out) *out = XIAOTAI_CLOUD_SERVICE_NOT_SENT;
        if (reason) *reason = XIAOTAI_CLOUD_SERVICE_BIND_REASON_NONE;
        return XIAOTAI_ERR_BUSY;
    }
    return first_service_production()->confirm(s, ref, ms, out, reason);
}
static const char k_grant[] =
    "{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"live-dev-01\",\"device_key\":\"live-secret-01\"}}";

static void observe_bind_state(const xiaotai_ui_binding_t *binding, void *ctx)
{
    (void)ctx;
    if (!binding) return;
    atomic_fetch_add(&g_state_events, 1U);
    if (binding->state == XIAOTAI_UI_BIND_PENDING_CONFIRM) atomic_store(&g_saw_pending_confirm, true);
}

static void observe_bind_expiry(const xiaotai_cloud_service_expiry *expiry, uint8_t bind_reason, void *ctx)
{
    (void)expiry;
    (void)ctx;
    atomic_store(&g_last_bind_reason, bind_reason);
    atomic_fetch_add(&g_expiry_events, 1U);
}

bool __wrap_xiaotai_clock_synced(void) { return true; }

static void respond(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *r)
{
    (void)ctx;
    const char *body = "{\"device-srv\":\"http://dev.test\",\"call-srv\":\"http://call.test\","
                       "\"mqtt-srv\":\"mqtt://broker.test\"}";
    if (strstr(q->url, "/report")) {
        atomic_fetch_add(&g_reports, 1U);
        if (atomic_load(&g_block_report)) {
            xiaotai_signal_give(&g_report_entered);
            (void)xiaotai_signal_take(&g_report_release, 10000U);
        }
        body = "{\"code\":200,\"data\":{\"code\":\"654321\",\"temp_client_id\":\"guest\",\"temp_token\":\"tok\"}}";
    } else if (strstr(q->url, "/token")) {
        assert(xiaotai_identity_matches("live-dev-01", "live-secret-01"));
        atomic_fetch_add(&g_logins, 1U);
        body = "{\"code\":200,\"data\":{\"mqtt_token\":\"tok\"}}";
    }
    r->body = (const uint8_t *)body;
    r->body_size = strlen(body);
    r->status = 200;
}

static _Thread_local unsigned g_in_port_mqtt_create;
static _Thread_local uintptr_t bulk_start, bulk_end;

void __real_xiaotai_mem_free(void *);
void __wrap_xiaotai_mem_free(void *p)
{
    if ((uintptr_t)p == bulk_start) bulk_start = bulk_end = 0;
    __real_xiaotai_mem_free(p);
}

xiaotai_err_t __real_xiaotai_mutex_init(xiaotai_mutex_t *);
xiaotai_err_t __wrap_xiaotai_mutex_init(xiaotai_mutex_t *mu)
{
    if (t_track_sync) {
        const unsigned n = atomic_fetch_add(&g_sync_mutex_inits, 1U) + 1U;
        if (atomic_exchange(&g_sync_hold_mutex_init, false)) {
            xiaotai_signal_give(&g_sync_init_entered);
            (void)__real_xiaotai_signal_take(&g_sync_init_release, 3000U);
        }
        if (atomic_load(&g_sync_fail_mutex_on) == (int)n) {
            return XIAOTAI_ERR_NO_MEM;
        }
    }
    return __real_xiaotai_mutex_init(mu);
}

void __real_xiaotai_mutex_deinit(xiaotai_mutex_t *);
void __wrap_xiaotai_mutex_deinit(xiaotai_mutex_t *mu)
{
    if (t_track_sync) atomic_fetch_add(&g_sync_mutex_deinits, 1U);
    __real_xiaotai_mutex_deinit(mu);
}

xiaotai_err_t __real_xiaotai_signal_init(xiaotai_signal_t *);
xiaotai_err_t __wrap_xiaotai_signal_init(xiaotai_signal_t *sig)
{
    assert((uintptr_t)sig < bulk_start || (uintptr_t)sig >= bulk_end);
    if (t_track_sync) {
        const unsigned n = atomic_fetch_add(&g_sync_sig_inits, 1U) + 1U;
        if (atomic_load(&g_sync_fail_sig_on) == (int)n) {
            return XIAOTAI_ERR_NO_MEM;
        }
    }
    return __real_xiaotai_signal_init(sig);
}

void __real_xiaotai_signal_deinit(xiaotai_signal_t *);
void __wrap_xiaotai_signal_deinit(xiaotai_signal_t *sig)
{
    if (t_track_sync) atomic_fetch_add(&g_sync_sig_deinits, 1U);
    __real_xiaotai_signal_deinit(sig);
}
static atomic_uint g_bulk_large_callocs;
static atomic_uint g_internal_header_callocs;
static atomic_bool g_has_external_ram;
static atomic_uint g_live_bind_ext_creates;
static atomic_uint g_live_bind_noext_creates;

bool __real_xiaotai_mem_has_external(void);
bool __wrap_xiaotai_mem_has_external(void)
{
    return atomic_load(&g_has_external_ram);
}

void *__real_xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size);
void *__wrap_xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size)
{
    if (count != 0U && size > SIZE_MAX / count) {
        return NULL;
    }
    const size_t total = count * size;
    if (g_in_port_mqtt_create == 0U) {
        if (total >= 1024U) {
            assert(kind == XIAOTAI_MEM_BULK);
            atomic_fetch_add(&g_bulk_large_callocs, 1U);
        } else if (kind == XIAOTAI_MEM_INTERNAL) {
            atomic_fetch_add(&g_internal_header_callocs, 1U);
        }
    }
    void *p = __real_xiaotai_mem_calloc(kind, count, size);
    if (p && kind == XIAOTAI_MEM_BULK) {
        bulk_start = (uintptr_t)p;
        bulk_end = bulk_start + total;
    }
    return p;
}

xiaotai_err_t __real_xiaotai_mqtt_create_with_options(const xiaotai_mqtt_config_t *,
                                                      const xiaotai_mqtt_create_options_t *, Client **);
xiaotai_err_t __wrap_xiaotai_mqtt_create_with_options(const xiaotai_mqtt_config_t *c,
                                                      const xiaotai_mqtt_create_options_t *o, Client **out)
{
    ++g_in_port_mqtt_create;
    xiaotai_err_t e = __real_xiaotai_mqtt_create_with_options(c, o, out);
    --g_in_port_mqtt_create;
    if (!e) {
        atomic_fetch_add(&g_opens, 1U);
        uint8_t qos = 1U;
        assert(xiaotai_mqtt_host_suback(*out, true, &qos, 1U) == XIAOTAI_OK);
    }
    return e;
}

xiaotai_err_t __real_xiaotai_mqtt_subscribe(Client *, const xiaotai_mqtt_topic_t *, size_t, int32_t *);
xiaotai_err_t __wrap_xiaotai_mqtt_subscribe(Client *c, const xiaotai_mqtt_topic_t *t, size_t n, int32_t *id)
{
    xiaotai_err_t e = __real_xiaotai_mqtt_subscribe(c, t, n, id);
    if (!e && atomic_load(&g_send_grant)) {
        size_t len = strlen(k_grant);
        assert(xiaotai_mqtt_host_message(c, t->topic, k_grant, len, 1, 5, false, false, &len, 1) == XIAOTAI_OK);
        assert(xiaotai_mqtt_host_flush(c, 500U) == XIAOTAI_OK);
    }
    return e;
}

xiaotai_err_t __real_xiaotai_mqtt_publish(Client *, const char *, const void *, size_t, uint8_t,
                                          xiaotai_mqtt_send_t, int32_t *);
xiaotai_err_t __wrap_xiaotai_mqtt_publish(Client *c, const char *topic, const void *data, size_t n, uint8_t qos,
                                          xiaotai_mqtt_send_t mode, int32_t *id)
{
    assert(xiaotai_identity_matches("live-dev-01", "live-secret-01"));
    atomic_fetch_add(&g_publishes, 1U);
    const int err = atomic_exchange(&g_publish_err, 0);
    if (err != 0) return (xiaotai_err_t)err;
    xiaotai_mqtt_host_puback(c, !atomic_load(&g_drop_puback));
    return __real_xiaotai_mqtt_publish(c, topic, data, n, qos, mode, id);
}

xiaotai_err_t __real_xiaotai_kv_backend_commit(uint32_t handle);
xiaotai_err_t __wrap_xiaotai_kv_backend_commit(uint32_t handle)
{
    xiaotai_ui_binding_t snap = {0};
    if (xiaotai_live_binding_state(&snap) == XIAOTAI_OK && snap.state == XIAOTAI_UI_BIND_SAVING) {
        assert(snap.code[0] == '\0');
        atomic_store(&g_saw_saving, true);
    }
    if (atomic_load(&g_reject_commit)) return XIAOTAI_FAIL;
    return __real_xiaotai_kv_backend_commit(handle);
}

xiaotai_err_t __real_xiaotai_cloud_service_bind_close(Session *s);
xiaotai_err_t __wrap_xiaotai_cloud_service_bind_close(Session *s)
{
    atomic_fetch_add(&g_bind_close_calls, 1U);
    closing = atomic_load(&g_hold_bind_close_busy);
    if (closing) return XIAOTAI_ERR_BUSY;
    return __real_xiaotai_cloud_service_bind_close(s);
}

xiaotai_err_t __real_xiaotai_task_create(const xiaotai_task_config_t *cfg, xiaotai_task_t *task);
xiaotai_err_t __wrap_xiaotai_task_create(const xiaotai_task_config_t *cfg, xiaotai_task_t *task)
{
    if (cfg && cfg->name && strcmp(cfg->name, "live_bind") == 0) {
        assert(cfg->stack == XIAOTAI_MEM_BULK);
        if (atomic_load(&g_has_external_ram)) {
            assert(cfg->stack_bytes >= 16384U);
            atomic_fetch_add(&g_live_bind_ext_creates, 1U);
        } else {
            assert(cfg->stack_bytes == 8192U);
            atomic_fetch_add(&g_live_bind_noext_creates, 1U);
        }
        atomic_fetch_add(&g_live_bind_task_creates, 1U);
    }
    return __real_xiaotai_task_create(cfg, task);
}

xiaotai_err_t __real_xiaotai_kv_get_str(const char *, const char *, char *, size_t, uint32_t);
xiaotai_err_t __wrap_xiaotai_kv_get_str(const char *space, const char *key, char *out, size_t cap, uint32_t ms)
{
    xiaotai_err_t err = __real_xiaotai_kv_get_str(space, key, out, cap, ms);
    if (!err && atomic_load(&g_bad_readback) && !strcmp(key, "secret")) out[0] ^= 1;
    return err;
}

static void on_settled(void *ctx)
{
    (void)ctx;
    xiaotai_signal_give(&g_settled);
}

static void settle(void)
{
    assert(xiaotai_run(on_settled, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_settled, 2000U));
}

typedef struct {
    xiaotai_err_t (*fn)(void *);
    void *arg;
    xiaotai_err_t result;
    xiaotai_signal_t done;
} owner_call_t;

static void owner_trampoline(void *ctx)
{
    owner_call_t *c = ctx;
    c->result = c->fn(c->arg);
    xiaotai_signal_give(&c->done);
}

static xiaotai_err_t run_on_owner(xiaotai_err_t (*fn)(void *), void *arg)
{
    owner_call_t c = {.fn = fn, .arg = arg};
    assert(xiaotai_signal_init(&c.done) == XIAOTAI_OK);
    assert(xiaotai_run(owner_trampoline, &c) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&c.done, 5000U));
    xiaotai_signal_deinit(&c.done);
    return c.result;
}

static void start_on_owner_async(owner_call_t *c, xiaotai_err_t (*fn)(void *), void *arg)
{
    c->fn = fn;
    c->arg = arg;
    c->result = XIAOTAI_FAIL;
    assert(xiaotai_signal_init(&c->done) == XIAOTAI_OK);
    assert(xiaotai_run(owner_trampoline, c) == XIAOTAI_OK);
}

static xiaotai_err_t wait_on_owner_async(owner_call_t *c)
{
    assert(xiaotai_signal_take(&c->done, 5000U));
    xiaotai_signal_deinit(&c->done);
    return c->result;
}

static xiaotai_err_t spy_load(char *id, size_t id_cap, char *key, size_t key_cap)
{
    if (atomic_exchange(&g_spy_load_block, false)) {
        xiaotai_signal_give(&g_load_entered);
        assert(xiaotai_signal_take(&g_load_release, 5000U));
    }
    const int mode = atomic_load(&g_spy_load_mode);
    if (mode == 1) {
        if (id_cap < sizeof("live-dev-01") || key_cap < sizeof("live-secret-01")) return XIAOTAI_ERR_INVALID_SIZE;
        memcpy(id, "live-dev-01", sizeof("live-dev-01"));
        memcpy(key, "live-secret-01", sizeof("live-secret-01"));
        return XIAOTAI_OK;
    }
    if (mode == 2) return XIAOTAI_ERR_NOT_FOUND;
    return identity_binding_fixture.read(id, id_cap, key, key_cap);
}

static xiaotai_err_t spy_service_login(first_session_t *session,
                                       const xiaotai_cloud_service_login_fields *fields,
                                       uint32_t ms)
{
    atomic_fetch_add(&g_spy_login_calls, 1U);
    if (atomic_exchange(&g_spy_login_block, false)) {
        xiaotai_signal_give(&g_login_entered);
        assert(xiaotai_signal_take(&g_login_release, 5000U));
    }
    if (atomic_load(&g_spy_login_fake_ok)) return XIAOTAI_OK;
    return first_service_production()->login(session, fields, ms);
}

static const first_service_t *make_spy_service(void)
{
    static first_service_t svc;
    svc = *first_service_production();
    svc.login = spy_service_login;
    return &svc;
}

static uint32_t rebind_gen_one(void) { return 1U; }
static xiaotai_err_t dummy_recover_ok(void) { return XIAOTAI_OK; }
static xiaotai_err_t dummy_replace_ok(uint32_t gen, const char *id, const char *key)
{
    (void)gen;
    (void)id;
    (void)key;
    return XIAOTAI_OK;
}

static xiaotai_err_t start_cb(void *arg) { return xiaotai_live_first_bind_start(*(const uint64_t *)arg); }

typedef struct {
    xiaotai_ui_action_t action;
    uint64_t generation;
    bool external;
} action_arg_t;

static xiaotai_err_t action_cb(void *arg)
{
    const action_arg_t *a = arg;
    return xiaotai_live_binding_action(a->action, a->generation, a->external);
}

static xiaotai_err_t recover_cb(void *arg)
{
    (void)arg;
    return xiaotai_live_binding_recover_login();
}

static xiaotai_ui_binding_t wait_for_state(uint8_t want_state, uint32_t timeout_ms)
{
    xiaotai_ui_binding_t b = {0};
    const int64_t deadline = xiaotai_time_us() + (int64_t)timeout_ms * 1000;
    for (;;) {
        if (xiaotai_live_binding_state(&b) == XIAOTAI_OK && b.state == want_state) return b;
        if (xiaotai_time_us() >= deadline) return b;
        xiaotai_delay_ms(5U);
    }
}

static Session *make_session(void)
{
    Session *s = NULL;
    const xiaotai_cloud_service_session_options opt = {
        .override_base = "http://base.test",
        .bind_budget_ms = 10000U,
        .cleanup_margin_ms = 1000U,
    };
    assert(xiaotai_cloud_service_session_create(&opt, &s) == XIAOTAI_OK);
    return s;
}

_Static_assert(XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM == 0,
               "default build must disable local bind confirmation (#311)");

static void boot(bool erase_kv, bool expect_bound, bool require_local_confirm, Session **out_session)
{
    if (*out_session) {
        xiaotai_live_binding_reset();
        assert(xiaotai_cloud_service_session_destroy(out_session) == XIAOTAI_OK);
    }
    xiaotai_live_binding_reset();
    xiaotai_framework_reset();
    xiaotai_preferences_reset();
    xiaotai_identity_reset();
    if (erase_kv) xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(respond, NULL, false);

    static const xiaotai_module_t id_mod = {.name = "identity", .init = xiaotai_engine_identity_init};
    static const xiaotai_module_t *const mods[] = {&id_mod};
    const xiaotai_framework_config_t fw = {.modules = mods, .module_count = 1U};
    const xiaotai_identity_config_t id_cfg = {
        .layout = XIAOTAI_IDENTITY_LAYOUT_STRINGS,
        .space = "fixture",
        .client_prefix = "unit",
    };
    assert(xiaotai_identity_configure(&id_cfg) == XIAOTAI_OK);
    assert(xiaotai_framework_start(&fw) == XIAOTAI_OK);
    assert(xiaotai_identity_matches("live-dev-01", "live-secret-01") == expect_bound);

    *out_session = make_session();
    xiaotai_live_binding_env_t env = xiaotai_live_binding_env_production(
        *out_session, "AA:BB:CC:DD:EE:FF", 400U, 20U,
        identity_binding_fixture.read, identity_binding_fixture.install,
        identity_binding_fixture.hold, identity_binding_fixture.release,
        observe_bind_state, NULL);
    /* Verify default production builder disables local confirmation unless opted in. */
    assert(!env.require_local_confirm);
    env.require_local_confirm = require_local_confirm;
    assert(xiaotai_live_binding_configure(&env) == XIAOTAI_OK);
    settle();
}

static void test_default_auto_bind_without_local_confirm(void)
{
    Session *s = NULL;
    atomic_store(&g_opens, 0);
    atomic_store(&g_publishes, 0);
    atomic_store(&g_logins, 0);
    atomic_store(&g_reports, 0);
    atomic_store(&g_drop_puback, false);
    atomic_store(&g_reject_commit, false);
    atomic_store(&g_bad_readback, false);
    atomic_store(&g_send_grant, true);
    atomic_store(&g_publish_err, 0);
    atomic_store(&g_saw_pending_confirm, false);
    atomic_store(&g_saw_saving, false);

    boot(true, false, false, &s);

    /* Zero generation rejected. */
    uint64_t g0 = 0U;
    assert(run_on_owner(start_cb, &g0) == XIAOTAI_ERR_INVALID_ARG);

    uint64_t g1 = 1U;
    assert(run_on_owner(start_cb, &g1) == XIAOTAI_OK);

    /* Default mode (#311): receiving a valid grant MUST NOT publish
     * PENDING_CONFIRM and MUST NOT block waiting for local BIND_CONFIRM. */
    assert(xiaotai_live_binding_wait_idle(5000U) == XIAOTAI_OK);
    settle();

    xiaotai_ui_binding_t b = {0};
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK);
    assert(!atomic_load(&g_saw_pending_confirm));
    assert(atomic_load(&g_saw_saving));
    assert(b.state == XIAOTAI_UI_BOUND && b.delivery == XIAOTAI_UI_DELIVERY_CONFIRMED);
    assert(b.code[0] == '\0');
    assert(xiaotai_identity_matches("live-dev-01", "live-secret-01"));
    assert(atomic_load(&g_publishes) == 1U);

    /* External confirm still refused with NOT_ALLOWED; local confirm invalid once bound. */
    action_arg_t ext = {.action = XIAOTAI_UI_BIND_CONFIRM, .generation = g1, .external = true};
    assert(run_on_owner(action_cb, &ext) == XIAOTAI_ERR_NOT_ALLOWED);
    action_arg_t loc = {.action = XIAOTAI_UI_BIND_CONFIRM, .generation = g1, .external = false};
    assert(run_on_owner(action_cb, &loc) == XIAOTAI_ERR_INVALID_STATE);

    /* Never retry after broker confirmation, and already-bound cannot start again. */
    action_arg_t ret = {.action = XIAOTAI_UI_BIND_RETRY, .generation = g1, .external = false};
    assert(run_on_owner(action_cb, &ret) == XIAOTAI_ERR_INVALID_STATE);
    uint64_t g2 = 2U;
    assert(run_on_owner(start_cb, &g2) == XIAOTAI_ERR_INVALID_STATE);
    /* Cannot mark unbound while stored identity is still VALID. */
    assert(xiaotai_live_binding_mark_unbound() == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK && b.state == XIAOTAI_UI_BOUND);

    xiaotai_live_binding_reset();
    assert(xiaotai_cloud_service_session_destroy(&s) == XIAOTAI_OK);
    puts("  [pass] live_binding default_auto_bind_without_local_confirm");
}

static void test_default_auto_bind_save_failed_retry_and_waiting_cancel(void)
{
    Session *s = NULL;
    atomic_store(&g_publishes, 0);
    atomic_store(&g_drop_puback, false);
    atomic_store(&g_reject_commit, false);
    atomic_store(&g_bad_readback, true);
    atomic_store(&g_send_grant, true);
    atomic_store(&g_publish_err, 0);
    atomic_store(&g_saw_pending_confirm, false);
    atomic_store(&g_saw_saving, false);

    boot(true, false, false, &s);

    /* Bad readback in default mode -> SAVE_FAILED without PENDING_CONFIRM,
     * never activates cached identity and never sends receipt! */
    uint64_t g1 = 10U;
    assert(run_on_owner(start_cb, &g1) == XIAOTAI_OK);
    assert(xiaotai_live_binding_wait_idle(5000U) == XIAOTAI_OK);
    settle();

    xiaotai_ui_binding_t b = {0};
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK);
    assert(!atomic_load(&g_saw_pending_confirm));
    assert(atomic_load(&g_saw_saving));
    assert(b.state == XIAOTAI_UI_BIND_SAVE_FAILED && b.delivery == XIAOTAI_UI_DELIVERY_NOT_SENT);
    assert(!xiaotai_identity_matches("live-dev-01", "live-secret-01"));
    assert(atomic_load(&g_publishes) == 0U);

    /* Fix storage, local BIND_RETRY starts fresh attempt and completes automatically. */
    atomic_store(&g_bad_readback, false);
    atomic_store(&g_saw_pending_confirm, false);
    action_arg_t ret = {.action = XIAOTAI_UI_BIND_RETRY, .generation = g1, .external = false};
    assert(run_on_owner(action_cb, &ret) == XIAOTAI_OK);
    assert(xiaotai_live_binding_wait_idle(5000U) == XIAOTAI_OK);
    settle();
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK);
    assert(!atomic_load(&g_saw_pending_confirm));
    assert(b.state == XIAOTAI_UI_BOUND && b.delivery == XIAOTAI_UI_DELIVERY_CONFIRMED && b.generation > g1);
    assert(xiaotai_identity_matches("live-dev-01", "live-secret-01"));
    assert(atomic_load(&g_publishes) == 1U);

    xiaotai_live_binding_reset();
    assert(xiaotai_cloud_service_session_destroy(&s) == XIAOTAI_OK);

    /* Cancel while WAITING in default mode: external refused, local closes cleanly. */
    atomic_store(&g_publishes, 0);
    atomic_store(&g_send_grant, false);
    atomic_store(&g_saw_pending_confirm, false);
    boot(true, false, false, &s);

    uint64_t g2 = 12U;
    assert(run_on_owner(start_cb, &g2) == XIAOTAI_OK);
    const int64_t code_dl = xiaotai_time_us() + 3000000LL;
    while (xiaotai_time_us() < code_dl) {
        if (xiaotai_live_binding_state(&b) == XIAOTAI_OK &&
            b.state == XIAOTAI_UI_BIND_WAITING && b.code[0] != '\0') {
            break;
        }
        xiaotai_delay_ms(5U);
    }
    assert(b.state == XIAOTAI_UI_BIND_WAITING && strcmp(b.code, "654321") == 0);

    action_arg_t ext_cancel = {.action = XIAOTAI_UI_BIND_CANCEL, .generation = g2, .external = true};
    assert(run_on_owner(action_cb, &ext_cancel) == XIAOTAI_ERR_NOT_ALLOWED);

    action_arg_t loc_cancel = {.action = XIAOTAI_UI_BIND_CANCEL, .generation = g2, .external = false};
    assert(run_on_owner(action_cb, &loc_cancel) == XIAOTAI_OK);
    assert(xiaotai_live_binding_wait_idle(3000U) == XIAOTAI_OK);
    settle();
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK);
    assert(!atomic_load(&g_saw_pending_confirm));
    assert(b.state == XIAOTAI_UI_UNBOUND && b.code[0] == '\0');
    assert(!xiaotai_identity_matches("live-dev-01", "live-secret-01"));
    assert(atomic_load(&g_publishes) == 0U);

    xiaotai_live_binding_reset();
    assert(xiaotai_cloud_service_session_destroy(&s) == XIAOTAI_OK);
    puts("  [pass] live_binding default_auto_bind_save_failed_retry_and_waiting_cancel");
}

static void start_and_wait_for_code(uint64_t gen)
{
    assert(run_on_owner(start_cb, &gen) == XIAOTAI_OK);
    xiaotai_ui_binding_t b = {0};
    for (unsigned i = 0U; i < 600U && !b.code[0]; ++i) {
        xiaotai_delay_ms(5U);
        assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK);
    }
    assert(b.state == XIAOTAI_UI_BIND_WAITING && b.code[0]);
    xiaotai_delay_ms(100U); /* let the worker enter the receive */
}

/* The product waits for the code to be entered in one three-minute receive. Cancel ends it. */
static void test_cancel_ends_a_blocked_receive(void)
{
    Session *s = NULL;
    atomic_store(&g_publishes, 0);
    atomic_store(&g_send_grant, false);
    boot(true, false, false, &s);
    xiaotai_live_binding_env_t env = xiaotai_live_binding_env_production(
        s, "AA:BB:CC:DD:EE:FF", 400U, 180000U,
        identity_binding_fixture.read, identity_binding_fixture.install,
        identity_binding_fixture.hold, identity_binding_fixture.release,
        observe_bind_state, NULL);
    assert(xiaotai_live_binding_configure(&env) == XIAOTAI_OK);

    uint64_t gen = 30U;
    start_and_wait_for_code(gen);

    action_arg_t cancel = {.action = XIAOTAI_UI_BIND_CANCEL, .generation = gen, .external = false};
    assert(run_on_owner(action_cb, &cancel) == XIAOTAI_OK);
    xiaotai_ui_binding_t b = wait_for_state(XIAOTAI_UI_UNBOUND, 2000U);
    assert(b.state == XIAOTAI_UI_UNBOUND && !b.code[0]);
    assert(xiaotai_live_binding_wait_idle(1000U) == XIAOTAI_OK);
    assert(!xiaotai_identity_matches("live-dev-01", "live-secret-01") && atomic_load(&g_publishes) == 0U);

    start_and_wait_for_code(gen + 1U);
    xiaotai_live_binding_reset_timeout(500U);
    assert(xiaotai_live_binding_wait_workers_idle(1500U) == XIAOTAI_OK);
    assert(xiaotai_cloud_service_session_destroy(&s) == XIAOTAI_OK);
    puts("  [pass] live_binding cancel_ends_a_blocked_receive");
}

static void test_default_auto_bind_unknown_delivery_not_sent_and_reboot_login(void)
{
    /* Part A: dropped PUBACK -> BOUND + DELIVERY_UNKNOWN -> BIND_RETRY -> CONFIRMED -> reboot login. */
    Session *s = NULL;
    atomic_store(&g_publishes, 0);
    atomic_store(&g_logins, 0);
    atomic_store(&g_drop_puback, true);
    atomic_store(&g_publish_err, 0);
    atomic_store(&g_reject_commit, false);
    atomic_store(&g_bad_readback, false);
    atomic_store(&g_send_grant, true);
    atomic_store(&g_saw_pending_confirm, false);

    boot(true, false, false, &s);
    uint64_t g1 = 15U;
    assert(run_on_owner(start_cb, &g1) == XIAOTAI_OK);
    assert(xiaotai_live_binding_wait_idle(5000U) == XIAOTAI_OK);
    settle();

    xiaotai_ui_binding_t b = {0};
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK);
    assert(!atomic_load(&g_saw_pending_confirm));
    assert(b.state == XIAOTAI_UI_BOUND && b.delivery == XIAOTAI_UI_DELIVERY_UNKNOWN);
    assert(xiaotai_identity_matches("live-dev-01", "live-secret-01"));
    assert(atomic_load(&g_publishes) == 1U);

    atomic_store(&g_drop_puback, false);
    action_arg_t ret = {.action = XIAOTAI_UI_BIND_RETRY, .generation = g1, .external = false};
    assert(run_on_owner(action_cb, &ret) == XIAOTAI_OK);
    assert(xiaotai_live_binding_wait_idle(4000U) == XIAOTAI_OK);
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK);
    assert(b.state == XIAOTAI_UI_BOUND && b.delivery == XIAOTAI_UI_DELIVERY_CONFIRMED);
    assert(atomic_load(&g_publishes) == 2U);

    boot(false, true, false, &s);
    assert(run_on_owner(recover_cb, NULL) == XIAOTAI_OK);
    assert(atomic_load(&g_logins) == 1U);
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK && b.state == XIAOTAI_UI_BOUND);

    xiaotai_live_binding_reset();
    assert(xiaotai_cloud_service_session_destroy(&s) == XIAOTAI_OK);

    /* Part B: retryable NOT_SENT (NO_MEM) in default mode -> BOUND + NOT_SENT -> BIND_RETRY -> CONFIRMED. */
    atomic_store(&g_publishes, 0);
    atomic_store(&g_logins, 0);
    atomic_store(&g_drop_puback, false);
    atomic_store(&g_publish_err, (int)XIAOTAI_ERR_NO_MEM);
    atomic_store(&g_send_grant, true);
    atomic_store(&g_saw_pending_confirm, false);

    boot(true, false, false, &s);
    uint64_t g2 = 16U;
    assert(run_on_owner(start_cb, &g2) == XIAOTAI_OK);
    assert(xiaotai_live_binding_wait_idle(5000U) == XIAOTAI_OK);
    settle();
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK);
    assert(!atomic_load(&g_saw_pending_confirm));
    assert(b.state == XIAOTAI_UI_BOUND && b.delivery == XIAOTAI_UI_DELIVERY_NOT_SENT);
    assert(xiaotai_identity_matches("live-dev-01", "live-secret-01"));

    action_arg_t ret2 = {.action = XIAOTAI_UI_BIND_RETRY, .generation = g2, .external = false};
    assert(run_on_owner(action_cb, &ret2) == XIAOTAI_OK);
    assert(xiaotai_live_binding_wait_idle(4000U) == XIAOTAI_OK);
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK);
    assert(b.state == XIAOTAI_UI_BOUND && b.delivery == XIAOTAI_UI_DELIVERY_CONFIRMED);
    assert(atomic_load(&g_publishes) == 2U);

    xiaotai_cloud_service_login_fields login = {
        .identity = {.device_id = "live-dev-01", .device_key = "live-secret-01"},
        .fingerprint = "AA:BB:CC:DD:EE:FF",
    };
    assert(xiaotai_cloud_service_session_login(s, &login, 1000U) == XIAOTAI_OK);
    assert(atomic_load(&g_logins) == 1U);

    xiaotai_live_binding_reset();
    assert(xiaotai_cloud_service_session_destroy(&s) == XIAOTAI_OK);
    puts("  [pass] live_binding default_auto_bind_unknown_delivery_not_sent_and_reboot_login");
}

static void test_optin_local_confirm_happy_path_and_external_rejection(void)
{
    Session *s = NULL;
    atomic_store(&g_opens, 0);
    atomic_store(&g_publishes, 0);
    atomic_store(&g_logins, 0);
    atomic_store(&g_reports, 0);
    atomic_store(&g_drop_puback, false);
    atomic_store(&g_reject_commit, false);
    atomic_store(&g_bad_readback, false);
    atomic_store(&g_send_grant, true);
    atomic_store(&g_publish_err, 0);
    atomic_store(&g_saw_pending_confirm, false);

    boot(true, false, true, &s);

    /* Zero generation rejected. */
    uint64_t g0 = 0U;
    assert(run_on_owner(start_cb, &g0) == XIAOTAI_ERR_INVALID_ARG);

    /* Start generation 1. */
    uint64_t g1 = 1U;
    assert(run_on_owner(start_cb, &g1) == XIAOTAI_OK);

    /* Wait until grant arrives -> PENDING_CONFIRM (code cleared from display). */
    xiaotai_ui_binding_t b = wait_for_state(XIAOTAI_UI_BIND_PENDING_CONFIRM, 3000U);
    assert(b.state == XIAOTAI_UI_BIND_PENDING_CONFIRM && b.generation == 1U);
    assert(b.code[0] == '\0');
    assert(!xiaotai_identity_matches("live-dev-01", "live-secret-01"));
    assert(atomic_load(&g_publishes) == 0U);

    /* Occupied -> BUSY on another start. */
    uint64_t g2 = 2U;
    assert(run_on_owner(start_cb, &g2) == XIAOTAI_ERR_BUSY);

    /* External confirm MUST be rejected with NOT_ALLOWED! */
    action_arg_t ext = {.action = XIAOTAI_UI_BIND_CONFIRM, .generation = 1U, .external = true};
    assert(run_on_owner(action_cb, &ext) == XIAOTAI_ERR_NOT_ALLOWED);
    assert(!xiaotai_identity_matches("live-dev-01", "live-secret-01"));

    /* Local confirm -> immediately transitions to SAVING (duplicate confirm
     * rejected) -> durable save + readback -> BOUND + DELIVERY_CONFIRMED! */
    action_arg_t loc = {.action = XIAOTAI_UI_BIND_CONFIRM, .generation = 1U, .external = false};
    assert(run_on_owner(action_cb, &loc) == XIAOTAI_OK);
    assert(run_on_owner(action_cb, &loc) == XIAOTAI_ERR_INVALID_STATE);
    action_arg_t late_cancel = {.action = XIAOTAI_UI_BIND_CANCEL, .generation = loc.generation};
    assert(run_on_owner(action_cb, &late_cancel) == XIAOTAI_ERR_INVALID_STATE);
    b = wait_for_state(XIAOTAI_UI_BOUND, 5000U);
    assert(b.state == XIAOTAI_UI_BOUND);
    assert(xiaotai_live_binding_wait_idle(5000U) == XIAOTAI_OK);
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK);
    assert(b.state == XIAOTAI_UI_BOUND && b.delivery == XIAOTAI_UI_DELIVERY_CONFIRMED);
    assert(xiaotai_identity_matches("live-dev-01", "live-secret-01"));
    assert(atomic_load(&g_publishes) == 1U);

    /* Never retry after broker confirmation! */
    action_arg_t ret = {.action = XIAOTAI_UI_BIND_RETRY, .generation = 1U, .external = false};
    assert(run_on_owner(action_cb, &ret) == XIAOTAI_ERR_INVALID_STATE);

    /* Already bound -> cannot start again. */
    assert(run_on_owner(start_cb, &g2) == XIAOTAI_ERR_INVALID_STATE);

    xiaotai_live_binding_reset();
    assert(xiaotai_cloud_service_session_destroy(&s) == XIAOTAI_OK);
    puts("  [pass] live_binding optin_local_confirm_happy_path_and_external_rejection");
}

static void test_optin_local_confirm_save_failed_and_cancel_and_retry(void)
{
    Session *s = NULL;
    atomic_store(&g_publishes, 0);
    atomic_store(&g_drop_puback, false);
    atomic_store(&g_reject_commit, false);
    atomic_store(&g_bad_readback, true);
    atomic_store(&g_send_grant, true);

    boot(true, false, true, &s);

    uint64_t g1 = 10U;
    assert(run_on_owner(start_cb, &g1) == XIAOTAI_OK);
    xiaotai_ui_binding_t b = wait_for_state(XIAOTAI_UI_BIND_PENDING_CONFIRM, 3000U);
    assert(b.state == XIAOTAI_UI_BIND_PENDING_CONFIRM);

    /* Local confirm with bad readback -> SAVE_FAILED, never active, never acked! */
    action_arg_t loc = {.action = XIAOTAI_UI_BIND_CONFIRM, .generation = g1, .external = false};
    assert(run_on_owner(action_cb, &loc) == XIAOTAI_OK);
    b = wait_for_state(XIAOTAI_UI_BIND_SAVE_FAILED, 3000U);
    assert(b.state == XIAOTAI_UI_BIND_SAVE_FAILED && b.delivery == XIAOTAI_UI_DELIVERY_NOT_SENT);
    assert(xiaotai_live_binding_wait_idle(3000U) == XIAOTAI_OK);
    assert(!xiaotai_identity_matches("live-dev-01", "live-secret-01"));
    assert(atomic_load(&g_publishes) == 0U);

    /* Fix storage, BIND_RETRY starts fresh attempt requiring fresh approval. */
    atomic_store(&g_bad_readback, false);
    action_arg_t ret = {.action = XIAOTAI_UI_BIND_RETRY, .generation = g1, .external = false};
    assert(run_on_owner(action_cb, &ret) == XIAOTAI_OK);
    b = wait_for_state(XIAOTAI_UI_BIND_PENDING_CONFIRM, 3000U);
    assert(b.state == XIAOTAI_UI_BIND_PENDING_CONFIRM && b.generation > g1);

    /* Cancel in PENDING_CONFIRM -> closes without installing or acknowledging. */
    action_arg_t cancel = {.action = XIAOTAI_UI_BIND_CANCEL, .generation = b.generation, .external = false};
    assert(run_on_owner(action_cb, &cancel) == XIAOTAI_OK);
    b = wait_for_state(XIAOTAI_UI_UNBOUND, 3000U);
    assert(b.state == XIAOTAI_UI_UNBOUND);
    assert(xiaotai_live_binding_wait_idle(3000U) == XIAOTAI_OK);
    assert(!xiaotai_identity_matches("live-dev-01", "live-secret-01"));
    assert(atomic_load(&g_publishes) == 0U);

    /* A cancelled binding starts again from the device, with a new code. */
    ret.generation = b.generation;
    assert(run_on_owner(action_cb, &ret) == XIAOTAI_OK);
    b = wait_for_state(XIAOTAI_UI_BIND_PENDING_CONFIRM, 3000U);
    assert(b.state == XIAOTAI_UI_BIND_PENDING_CONFIRM && b.generation > ret.generation);

    xiaotai_live_binding_reset();
    assert(xiaotai_cloud_service_session_destroy(&s) == XIAOTAI_OK);
    puts("  [pass] live_binding optin_local_confirm_save_failed_and_cancel_and_retry");
}

static void test_optin_local_confirm_unknown_delivery_retry_and_power_loss_reboot_login(void)
{
    Session *s = NULL;
    atomic_store(&g_publishes, 0);
    atomic_store(&g_logins, 0);
    atomic_store(&g_drop_puback, true);
    atomic_store(&g_reject_commit, false);
    atomic_store(&g_bad_readback, false);
    atomic_store(&g_send_grant, true);

    boot(true, false, true, &s);
    uint64_t g1 = 20U;
    assert(run_on_owner(start_cb, &g1) == XIAOTAI_OK);
    xiaotai_ui_binding_t b = wait_for_state(XIAOTAI_UI_BIND_PENDING_CONFIRM, 3000U);
    assert(b.state == XIAOTAI_UI_BIND_PENDING_CONFIRM);

    action_arg_t loc = {.action = XIAOTAI_UI_BIND_CONFIRM, .generation = g1, .external = false};
    assert(run_on_owner(action_cb, &loc) == XIAOTAI_OK);
    assert(xiaotai_live_binding_wait_idle(4000U) == XIAOTAI_OK);
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK);
    assert(b.state == XIAOTAI_UI_BOUND && b.delivery == XIAOTAI_UI_DELIVERY_UNKNOWN);
    assert(xiaotai_identity_matches("live-dev-01", "live-secret-01"));
    assert(atomic_load(&g_publishes) == 1U);

    /* Retry receipt ONLY under the same verified identity -> CONFIRMED! */
    atomic_store(&g_drop_puback, false);
    action_arg_t ret = {.action = XIAOTAI_UI_BIND_RETRY, .generation = g1, .external = false};
    assert(run_on_owner(action_cb, &ret) == XIAOTAI_OK);
    assert(xiaotai_live_binding_wait_idle(4000U) == XIAOTAI_OK);
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK);
    assert(b.state == XIAOTAI_UI_BOUND && b.delivery == XIAOTAI_UI_DELIVERY_CONFIRMED);
    assert(atomic_load(&g_publishes) == 2U);

    /* Power-loss reboot recovery: reboot preserving KV -> identity loaded -> login succeeds! */
    boot(false, true, true, &s);
    assert(run_on_owner(recover_cb, NULL) == XIAOTAI_OK);
    assert(atomic_load(&g_logins) == 1U);
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK && b.state == XIAOTAI_UI_BOUND);

    xiaotai_live_binding_reset();
    assert(xiaotai_cloud_service_session_destroy(&s) == XIAOTAI_OK);
    puts("  [pass] live_binding optin_local_confirm_unknown_delivery_retry_and_power_loss_reboot_login");
}

static void test_cancel_during_report_never_exposes_late_code(void)
{
    Session *s = NULL;
    atomic_store(&g_send_grant, false);
    atomic_store(&g_block_report, true);
    boot(true, false, false, &s);
    uint64_t gen = 1U;
    assert(run_on_owner(start_cb, &gen) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_report_entered, 3000U));
    action_arg_t cancel = {.action = XIAOTAI_UI_BIND_CANCEL, .generation = gen};
    assert(run_on_owner(action_cb, &cancel) == XIAOTAI_OK);

    /* Hold cleanup open to inspect the snapshot after report returned. */
    atomic_store(&g_bind_close_calls, 0U);
    atomic_store(&g_hold_bind_close_busy, true);
    atomic_store(&g_block_report, false);
    xiaotai_signal_give(&g_report_release);
    const int64_t deadline = xiaotai_time_us() + 2000000LL;
    while (!atomic_load(&g_bind_close_calls) && xiaotai_time_us() < deadline) xiaotai_delay_ms(5U);
    assert(atomic_load(&g_bind_close_calls));
    xiaotai_ui_binding_t b;
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK && !b.code[0]);
    atomic_store(&g_hold_bind_close_busy, false);
    assert(xiaotai_live_binding_wait_idle(3000U) == XIAOTAI_OK);
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK && b.state == XIAOTAI_UI_UNBOUND);
    xiaotai_live_binding_reset();
    assert(xiaotai_cloud_service_session_destroy(&s) == XIAOTAI_OK);
}

static void test_reset_interrupts_close(void)
{
    Session *s = NULL;
    g_send_grant = false;
    g_block_report = true;
    boot(true, false, false, &s);
    uint64_t gen = 1;
    assert(run_on_owner(start_cb, &gen) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_report_entered, 3000));
    action_arg_t cancel = {.action = XIAOTAI_UI_BIND_CANCEL, .generation = gen};
    assert(run_on_owner(action_cb, &cancel) == XIAOTAI_OK);
    g_hold_bind_close_busy = stretch_close = true;
    g_block_report = false;
    xiaotai_signal_give(&g_report_release);
    assert(xiaotai_signal_take(&backoff, 2000));
    g_hold_bind_close_busy = false;
    xiaotai_live_binding_reset_timeout(500);
    assert(!xiaotai_live_binding_wait_workers_idle(500));
    assert(!xiaotai_cloud_service_session_destroy(&s));
}

static void test_p0_5_reset_timeout_while_worker_blocked_in_slow_call(void)
{
    Session *s = NULL;
    atomic_store(&g_reports, 0);
    atomic_store(&g_send_grant, false);
    atomic_store(&g_block_report, true);

    boot(true, false, false, &s);
    /* Configure a realistic 10s step timeout (> 5s reset wait window) so a slow
     * report() succeeds AFTER reset() times out; unpatched reset() zeroes fb
     * while the worker is still inside first_bind_start() -> NULL deref! */
    const xiaotai_live_binding_env_t slow_env = xiaotai_live_binding_env_production(
        s, "AA:BB:CC:DD:EE:FF", 10000U, 20U,
        identity_binding_fixture.read, identity_binding_fixture.install,
        identity_binding_fixture.hold, identity_binding_fixture.release,
        NULL, NULL);
    assert(xiaotai_live_binding_configure(&slow_env) == XIAOTAI_OK);
    uint64_t g1 = 30U;
    assert(run_on_owner(start_cb, &g1) == XIAOTAI_OK);
    /* Wait until bind_worker is actively blocked inside first_bind_start -> report(). */
    assert(xiaotai_signal_take(&g_report_entered, 3000U));

    /* Reset with a short timeout while worker is still blocked in report()
     * (worker has NOT exited when reset returns). Reset MUST NOT clear/zero
     * the fb/env still used by the live worker! */
    xiaotai_live_binding_reset_timeout(60U);

    /* Now unblock report() AFTER reset has returned: detached worker must
     * unwind cleanly without NULL dereference, UAF, or leaking memory! */
    atomic_store(&g_block_report, false);
    xiaotai_signal_give(&g_report_release);
    assert(xiaotai_live_binding_wait_workers_idle(3000U) == XIAOTAI_OK);

    /* State remains clean UNBOUND after detached worker unwound. */
    xiaotai_ui_binding_t b = {0};
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK && b.state == XIAOTAI_UI_UNBOUND);

    assert(xiaotai_cloud_service_session_destroy(&s) == XIAOTAI_OK);
    puts("  [pass] live_binding p0_5_reset_timeout_while_worker_blocked_in_slow_call");
}

/* P0-3: When durable identity save succeeds (BOUND) but receipt publish returns NOT_SENT:
 *   Part A (retryable NO_MEM): delivery stays NOT_SENT (never forged CONFIRMED), BIND_RETRY
 *     IS permitted and retries receipt to CONFIRMED, closing s->binding so login succeeds.
 *   Part B (non-retryable INVALID_ARG -> FIRST_STOPPED): delivery stays NOT_SENT, s->binding
 *     is closed immediately so subsequent cloud login succeeds instead of permanently BUSY. */
static void test_p0_3_not_sent_receipt_retry_and_close(void)
{
    /* Part A: retryable NOT_SENT (XIAOTAI_ERR_NO_MEM) */
    Session *s = NULL;
    atomic_store(&g_publishes, 0);
    atomic_store(&g_logins, 0);
    atomic_store(&g_drop_puback, false);
    atomic_store(&g_publish_err, (int)XIAOTAI_ERR_NO_MEM);
    atomic_store(&g_reject_commit, false);
    atomic_store(&g_bad_readback, false);
    atomic_store(&g_send_grant, true);

    boot(true, false, true, &s);
    uint64_t g1 = 40U;
    assert(run_on_owner(start_cb, &g1) == XIAOTAI_OK);
    xiaotai_ui_binding_t b = wait_for_state(XIAOTAI_UI_BIND_PENDING_CONFIRM, 3000U);
    assert(b.state == XIAOTAI_UI_BIND_PENDING_CONFIRM);

    action_arg_t loc = {.action = XIAOTAI_UI_BIND_CONFIRM, .generation = g1, .external = false};
    assert(run_on_owner(action_cb, &loc) == XIAOTAI_OK);
    assert(xiaotai_live_binding_wait_idle(4000U) == XIAOTAI_OK);
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK);
    /* Identity IS durably saved, receipt is genuinely NOT_SENT (never forged CONFIRMED). */
    assert(b.state == XIAOTAI_UI_BOUND && b.delivery == XIAOTAI_UI_DELIVERY_NOT_SENT);
    assert(xiaotai_identity_matches("live-dev-01", "live-secret-01"));

    /* BIND_RETRY MUST be allowed on retryable NOT_SENT -> succeeds -> CONFIRMED -> closes binding! */
    action_arg_t ret = {.action = XIAOTAI_UI_BIND_RETRY, .generation = g1, .external = false};
    assert(run_on_owner(action_cb, &ret) == XIAOTAI_OK);
    assert(xiaotai_live_binding_wait_idle(4000U) == XIAOTAI_OK);
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK);
    assert(b.state == XIAOTAI_UI_BOUND && b.delivery == XIAOTAI_UI_DELIVERY_CONFIRMED);
    assert(atomic_load(&g_publishes) == 2U);

    /* s->binding MUST now be closed so cloud login succeeds immediately (not BUSY)! */
    xiaotai_cloud_service_login_fields login = {
        .identity = {.device_id = "live-dev-01", .device_key = "live-secret-01"},
        .fingerprint = "AA:BB:CC:DD:EE:FF",
    };
    assert(xiaotai_cloud_service_session_login(s, &login, 1000U) == XIAOTAI_OK);
    assert(atomic_load(&g_logins) == 1U);

    xiaotai_live_binding_reset();
    assert(xiaotai_cloud_service_session_destroy(&s) == XIAOTAI_OK);

    /* Part B: non-retryable NOT_SENT (XIAOTAI_ERR_INVALID_ARG -> FIRST_STOPPED) */
    atomic_store(&g_publishes, 0);
    atomic_store(&g_logins, 0);
    atomic_store(&g_drop_puback, false);
    atomic_store(&g_publish_err, (int)XIAOTAI_ERR_INVALID_ARG);
    atomic_store(&g_send_grant, true);

    boot(true, false, true, &s);
    uint64_t g2 = 41U;
    assert(run_on_owner(start_cb, &g2) == XIAOTAI_OK);
    b = wait_for_state(XIAOTAI_UI_BIND_PENDING_CONFIRM, 3000U);
    assert(b.state == XIAOTAI_UI_BIND_PENDING_CONFIRM);

    action_arg_t loc2 = {.action = XIAOTAI_UI_BIND_CONFIRM, .generation = g2, .external = false};
    assert(run_on_owner(action_cb, &loc2) == XIAOTAI_OK);
    assert(xiaotai_live_binding_wait_idle(4000U) == XIAOTAI_OK);
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK);
    assert(b.state == XIAOTAI_UI_BOUND && b.delivery == XIAOTAI_UI_DELIVERY_NOT_SENT);
    assert(xiaotai_identity_matches("live-dev-01", "live-secret-01"));

    /* Non-retryable NOT_SENT must have closed s->binding immediately so login succeeds! */
    assert(xiaotai_cloud_service_session_login(s, &login, 1000U) == XIAOTAI_OK);
    assert(atomic_load(&g_logins) == 1U);

    xiaotai_live_binding_reset();
    assert(xiaotai_cloud_service_session_destroy(&s) == XIAOTAI_OK);
    puts("  [pass] live_binding p0_3_not_sent_receipt_retry_and_close");
}

/* Commit 5 P0-3 gap: close_bound hitting BUSY for > 1 second must NEVER abandon
 * closing or revoke retry eligibility; once BUSY clears, binding closes cleanly
 * and subsequent cloud login succeeds. */
static void test_c5_2_close_bound_busy_over_1s_never_abandons(void)
{
    Session *s = NULL;
    atomic_store(&g_publishes, 0);
    atomic_store(&g_logins, 0);
    atomic_store(&g_drop_puback, true);
    atomic_store(&g_publish_err, 0);
    atomic_store(&g_reject_commit, false);
    atomic_store(&g_bad_readback, false);
    atomic_store(&g_send_grant, true);
    atomic_store(&g_hold_bind_close_busy, false);
    atomic_store(&g_bind_close_calls, 0);

    boot(true, false, true, &s);
    uint64_t g1 = 50U;
    assert(run_on_owner(start_cb, &g1) == XIAOTAI_OK);
    xiaotai_ui_binding_t b = wait_for_state(XIAOTAI_UI_BIND_PENDING_CONFIRM, 3000U);
    assert(b.state == XIAOTAI_UI_BIND_PENDING_CONFIRM);

    action_arg_t loc = {.action = XIAOTAI_UI_BIND_CONFIRM, .generation = g1, .external = false};
    assert(run_on_owner(action_cb, &loc) == XIAOTAI_OK);
    assert(xiaotai_live_binding_wait_idle(4000U) == XIAOTAI_OK);
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK);
    assert(b.state == XIAOTAI_UI_BOUND && b.delivery == XIAOTAI_UI_DELIVERY_UNKNOWN);

    /* Hold bind_close in BUSY for 1250ms (> old 1000ms abandon threshold!). */
    atomic_store(&g_hold_bind_close_busy, true);
    assert(xiaotai_live_binding_close_bound() == XIAOTAI_OK);
    xiaotai_delay_ms(1250U);
    assert(atomic_load(&g_bind_close_calls) > 0U);

    /* Release BUSY: persistent close_pending must complete closing cleanly! */
    atomic_store(&g_hold_bind_close_busy, false);
    const int64_t deadline = xiaotai_time_us() + 3000000LL;
    xiaotai_cloud_service_login_fields login = {
        .identity = {.device_id = "live-dev-01", .device_key = "live-secret-01"},
        .fingerprint = "AA:BB:CC:DD:EE:FF",
    };
    xiaotai_err_t lerr = XIAOTAI_ERR_BUSY;
    while (xiaotai_time_us() < deadline) {
        lerr = xiaotai_cloud_service_session_login(s, &login, 500U);
        if (lerr == XIAOTAI_OK) break;
        assert(lerr == XIAOTAI_ERR_BUSY);
        xiaotai_delay_ms(20U);
    }
    assert(lerr == XIAOTAI_OK);
    assert(atomic_load(&g_logins) == 1U);
    /* Delivery must remain UNKNOWN (never forged CONFIRMED!). */
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK);
    assert(b.state == XIAOTAI_UI_BOUND && b.delivery == XIAOTAI_UI_DELIVERY_UNKNOWN);

    xiaotai_live_binding_reset();
    assert(xiaotai_cloud_service_session_destroy(&s) == XIAOTAI_OK);
    puts("  [pass] live_binding c5_2_close_bound_busy_over_1s_never_abandons");
}

typedef struct {
    xiaotai_signal_t go;
    xiaotai_signal_t done;
    xiaotai_err_t result;
} sync_race_worker_t;

static void sync_race_entry(void *arg)
{
    sync_race_worker_t *w = arg;
    assert(xiaotai_signal_take(&w->go, 3000U));
    xiaotai_ui_binding_t b = {0};
    t_track_sync = true;
    w->result = xiaotai_live_binding_state(&b);
    t_track_sync = false;
    xiaotai_signal_give(&w->done);
    xiaotai_task_exit();
}

/* Item 3a: partial init failure in ensure_sync() must clean up created handles and stay retryable. */
static void test_item3a_ensure_sync_partial_init_rollback(void)
{
    xiaotai_ui_binding_t b = {0};
    atomic_store(&g_sync_mutex_inits, 0U);
    atomic_store(&g_sync_mutex_deinits, 0U);
    atomic_store(&g_sync_sig_inits, 0U);
    atomic_store(&g_sync_sig_deinits, 0U);
    atomic_store(&g_sync_hold_mutex_init, false);

    /* Fail mutex_init -> NO_MEM, zero deinits. */
    atomic_store(&g_sync_fail_mutex_on, 1);
    atomic_store(&g_sync_fail_sig_on, 0);
    t_track_sync = true;
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_ERR_NO_MEM);
    t_track_sync = false;
    assert(atomic_load(&g_sync_mutex_inits) == 1U && atomic_load(&g_sync_mutex_deinits) == 0U);
    assert(atomic_load(&g_sync_sig_inits) == 0U && atomic_load(&g_sync_sig_deinits) == 0U);

    /* Fail 1st signal_init (idle_sig) -> NO_MEM, mutex destroyed (no leak). */
    atomic_store(&g_sync_fail_mutex_on, 0);
    atomic_store(&g_sync_fail_sig_on, 1);
    t_track_sync = true;
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_ERR_NO_MEM);
    t_track_sync = false;
    assert(atomic_load(&g_sync_mutex_inits) == 2U && atomic_load(&g_sync_mutex_deinits) == 1U);
    assert(atomic_load(&g_sync_sig_inits) == 1U && atomic_load(&g_sync_sig_deinits) == 0U);

    /* Fail 2nd signal_init (workers_idle, tracked call #3) -> NO_MEM, idle_sig & mutex both destroyed. */
    atomic_store(&g_sync_fail_sig_on, 3);
    t_track_sync = true;
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_ERR_NO_MEM);
    t_track_sync = false;
    assert(atomic_load(&g_sync_mutex_inits) == 3U && atomic_load(&g_sync_mutex_deinits) == 2U);
    assert(atomic_load(&g_sync_sig_inits) == 3U && atomic_load(&g_sync_sig_deinits) == 1U);
    atomic_store(&g_sync_fail_sig_on, 0);
    puts("  [pass] live_binding item3a_ensure_sync_partial_init_rollback");
}

/* Item 3b: concurrent cold start in ensure_sync() must initialize mutex/signals exactly once. */
static void test_item3b_ensure_sync_cold_start_race(void)
{
    enum { CONTENDERS = 6 };
    sync_race_worker_t winner = {0};
    sync_race_worker_t contenders[CONTENDERS];
    memset(contenders, 0, sizeof contenders);
    assert(xiaotai_signal_init(&winner.go) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&winner.done) == XIAOTAI_OK);
    for (unsigned i = 0; i < CONTENDERS; ++i) {
        assert(xiaotai_signal_init(&contenders[i].go) == XIAOTAI_OK);
        assert(xiaotai_signal_init(&contenders[i].done) == XIAOTAI_OK);
    }

    atomic_store(&g_sync_mutex_inits, 0U);
    atomic_store(&g_sync_mutex_deinits, 0U);
    atomic_store(&g_sync_sig_inits, 0U);
    atomic_store(&g_sync_sig_deinits, 0U);
    atomic_store(&g_sync_fail_mutex_on, 0);
    atomic_store(&g_sync_fail_sig_on, 0);
    atomic_store(&g_sync_hold_mutex_init, true);

    xiaotai_task_t task;
    const xiaotai_task_config_t wcfg = {
        .name = "sync_win", .entry = sync_race_entry, .arg = &winner,
        .stack_bytes = 8192U, .stack = XIAOTAI_MEM_INTERNAL, .priority = 4U, .core = XIAOTAI_CORE_ANY,
    };
    assert(xiaotai_task_create(&wcfg, &task) == XIAOTAI_OK);
    xiaotai_signal_give(&winner.go);
    assert(xiaotai_signal_take(&g_sync_init_entered, 3000U));

    for (unsigned i = 0; i < CONTENDERS; ++i) {
        const xiaotai_task_config_t ccfg = {
            .name = "sync_race", .entry = sync_race_entry, .arg = &contenders[i],
            .stack_bytes = 8192U, .stack = XIAOTAI_MEM_INTERNAL, .priority = 4U, .core = XIAOTAI_CORE_ANY,
        };
        assert(xiaotai_task_create(&ccfg, &task) == XIAOTAI_OK);
        xiaotai_signal_give(&contenders[i].go);
    }
    for (unsigned i = 0; i < CONTENDERS; ++i) {
        assert(xiaotai_signal_take(&contenders[i].done, 3000U));
        assert(contenders[i].result == XIAOTAI_ERR_BUSY);
    }
    /* No contender may enter mutex_init or signal_init while winner is in SYNC_INITING. */
    assert(atomic_load(&g_sync_mutex_inits) == 1U);
    assert(atomic_load(&g_sync_sig_inits) == 0U);

    xiaotai_signal_give(&g_sync_init_release);
    assert(xiaotai_signal_take(&winner.done, 3000U));
    assert(winner.result == XIAOTAI_OK);
    assert(atomic_load(&g_sync_mutex_inits) == 1U && atomic_load(&g_sync_mutex_deinits) == 0U);
    assert(atomic_load(&g_sync_sig_inits) == 2U && atomic_load(&g_sync_sig_deinits) == 0U);

    /* Subsequent concurrent calls all succeed without reinitializing. */
    for (unsigned i = 0; i < CONTENDERS; ++i) {
        const xiaotai_task_config_t ccfg = {
            .name = "sync_post", .entry = sync_race_entry, .arg = &contenders[i],
            .stack_bytes = 8192U, .stack = XIAOTAI_MEM_INTERNAL, .priority = 4U, .core = XIAOTAI_CORE_ANY,
        };
        assert(xiaotai_task_create(&ccfg, &task) == XIAOTAI_OK);
        xiaotai_signal_give(&contenders[i].go);
    }
    for (unsigned i = 0; i < CONTENDERS; ++i) {
        assert(xiaotai_signal_take(&contenders[i].done, 3000U));
        assert(contenders[i].result == XIAOTAI_OK);
    }
    assert(atomic_load(&g_sync_mutex_inits) == 1U && atomic_load(&g_sync_sig_inits) == 2U);

    for (unsigned i = 0; i < CONTENDERS; ++i) {
        xiaotai_signal_deinit(&contenders[i].done);
        xiaotai_signal_deinit(&contenders[i].go);
    }
    xiaotai_signal_deinit(&winner.done);
    xiaotai_signal_deinit(&winner.go);
    puts("  [pass] live_binding item3b_ensure_sync_cold_start_race");
}

/* Item 1: recover_login rejects close_pending/active session, holds busy during first_bind_login,
 * rechecks configured/epoch after re-lock, and clears stale bind_reason. */
static void test_item1_recover_login_concurrency_and_close_pending(void)
{
    Session *s = NULL;
    atomic_store(&g_publishes, 0U);
    atomic_store(&g_logins, 0U);
    atomic_store(&g_drop_puback, true);
    atomic_store(&g_publish_err, 0);
    atomic_store(&g_reject_commit, false);
    atomic_store(&g_bad_readback, false);
    atomic_store(&g_send_grant, true);
    atomic_store(&g_hold_bind_close_busy, false);
    atomic_store(&g_bind_close_calls, 0U);
    atomic_store(&g_spy_load_mode, 0);
    atomic_store(&g_spy_load_block, false);
    atomic_store(&g_spy_login_calls, 0U);
    atomic_store(&g_spy_login_block, false);
    atomic_store(&g_spy_login_fake_ok, false);

    /* Part A: open session (receipt_retryable) & WORK_CLOSE_BOUND backoff (close_pending && !busy). */
    boot(true, false, true, &s);
    xiaotai_live_binding_env_t env = xiaotai_live_binding_env_production(
        s, "AA:BB:CC:DD:EE:FF", 400U, 20U,
        identity_binding_fixture.read, identity_binding_fixture.install,
        identity_binding_fixture.hold, identity_binding_fixture.release,
        observe_bind_state, NULL);
    env.require_local_confirm = true;
    env.service = make_spy_service();
    env.on_expiry = observe_bind_expiry;
    assert(xiaotai_live_binding_configure(&env) == XIAOTAI_OK);

    uint64_t g1 = 60U;
    assert(run_on_owner(start_cb, &g1) == XIAOTAI_OK);
    xiaotai_ui_binding_t b = wait_for_state(XIAOTAI_UI_BIND_PENDING_CONFIRM, 3000U);
    assert(b.state == XIAOTAI_UI_BIND_PENDING_CONFIRM);
    action_arg_t loc = {.action = XIAOTAI_UI_BIND_CONFIRM, .generation = g1, .external = false};
    assert(run_on_owner(action_cb, &loc) == XIAOTAI_OK);
    assert(xiaotai_live_binding_wait_idle(4000U) == XIAOTAI_OK);
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK);
    assert(b.state == XIAOTAI_UI_BOUND && b.delivery == XIAOTAI_UI_DELIVERY_UNKNOWN);

    /* While worker holds active unclosed session (receipt_retryable), recover_login must refuse BUSY without calling login. */
    assert(run_on_owner(recover_cb, NULL) == XIAOTAI_ERR_BUSY);
    assert(atomic_load(&g_spy_login_calls) == 0U);

    /* Enter WORK_CLOSE_BOUND backoff: busy == false, close_pending == true, worker still owns w->fb.session. */
    atomic_store(&g_hold_bind_close_busy, true);
    atomic_store(&g_pause_close_backoff, true);
    assert(xiaotai_live_binding_close_bound() == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_close_backoff_entered, 3000U));
    assert(xiaotai_live_binding_wait_idle(0U) == XIAOTAI_OK);
    assert(xiaotai_live_binding_close_pending());
    assert(run_on_owner(recover_cb, NULL) == XIAOTAI_ERR_BUSY);
    assert(atomic_load(&g_spy_login_calls) == 0U);

    /* Release backoff and finish closing cleanly. */
    atomic_store(&g_hold_bind_close_busy, false);
    xiaotai_signal_give(&g_close_backoff_release);
    const int64_t dl = xiaotai_time_us() + 3000000LL;
    while (xiaotai_live_binding_close_pending() && xiaotai_time_us() < dl) xiaotai_delay_ms(5U);
    assert(!xiaotai_live_binding_close_pending());
    assert(xiaotai_live_binding_wait_idle(3000U) == XIAOTAI_OK);

    /* Part B: recover_login holds s_bind.busy == true during first_bind_login, clears on exit,
     * and rejects publishing BOUND if reset() or reset()+configure() raced while unlocked. */
    boot(false, true, false, &s);
    env = xiaotai_live_binding_env_production(
        s, "AA:BB:CC:DD:EE:FF", 400U, 20U,
        identity_binding_fixture.read, identity_binding_fixture.install,
        identity_binding_fixture.hold, identity_binding_fixture.release,
        observe_bind_state, NULL);
    env.service = make_spy_service();
    env.on_expiry = observe_bind_expiry;
    assert(xiaotai_live_binding_configure(&env) == XIAOTAI_OK);

    /* B1: busy is true during login, configure/mark_unbound/wait_idle(0) observe busy; exit clears busy. */
    atomic_store(&g_spy_login_fake_ok, true);
    atomic_store(&g_spy_login_block, true);
    owner_call_t rec = {0};
    start_on_owner_async(&rec, recover_cb, NULL);
    assert(xiaotai_signal_take(&g_login_entered, 3000U));
    assert(xiaotai_live_binding_wait_idle(0U) == XIAOTAI_ERR_TIMEOUT);
    assert(xiaotai_live_binding_configure(&env) == XIAOTAI_ERR_BUSY);
    assert(xiaotai_live_binding_mark_unbound() == XIAOTAI_ERR_BUSY);
    xiaotai_signal_give(&g_login_release);
    assert(wait_on_owner_async(&rec) == XIAOTAI_OK);
    assert(xiaotai_live_binding_wait_idle(1000U) == XIAOTAI_OK);
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK && b.state == XIAOTAI_UI_BOUND && b.generation == 1U);

    /* B2: concurrent reset_timeout(0) during first_bind_login must NOT bump generation or publish BOUND. */
    xiaotai_live_binding_reset();
    assert(xiaotai_live_binding_configure(&env) == XIAOTAI_OK);
    atomic_store(&g_spy_login_block, true);
    start_on_owner_async(&rec, recover_cb, NULL);
    assert(xiaotai_signal_take(&g_login_entered, 3000U));
    xiaotai_live_binding_reset_timeout(0U);
    xiaotai_signal_give(&g_login_release);
    assert(wait_on_owner_async(&rec) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_live_binding_wait_workers_idle(3000U) == XIAOTAI_OK);
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK && b.state == XIAOTAI_UI_UNBOUND && b.generation == 0U);
    assert(xiaotai_live_binding_last_generation() == 0U);

    /* B3: concurrent reset_timeout(0) + configure() during first_bind_login must NOT publish into new epoch. */
    assert(xiaotai_live_binding_configure(&env) == XIAOTAI_OK);
    atomic_store(&g_spy_login_block, true);
    start_on_owner_async(&rec, recover_cb, NULL);
    assert(xiaotai_signal_take(&g_login_entered, 3000U));
    xiaotai_live_binding_reset_timeout(0U);
    assert(xiaotai_live_binding_configure(&env) == XIAOTAI_OK);
    xiaotai_signal_give(&g_login_release);
    assert(wait_on_owner_async(&rec) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_live_binding_wait_workers_idle(3000U) == XIAOTAI_OK);
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK && b.state == XIAOTAI_UI_UNBOUND && b.generation == 0U);

    atomic_store(&g_spy_login_fake_ok, false);
    xiaotai_live_binding_reset();
    assert(xiaotai_cloud_service_session_destroy(&s) == XIAOTAI_OK);
    puts("  [pass] live_binding item1_recover_login_concurrency_and_close_pending");
}

/* Item 2: XIAOTAI_UI_BIND_RETRY must recheck configured/epoch/generation/busy after check_login_identity unlock. */
static void test_item2_bind_retry_recheck_after_unlock(void)
{
    Session *s = NULL;
    atomic_store(&g_publishes, 0U);
    atomic_store(&g_drop_puback, false);
    atomic_store(&g_reject_commit, true);
    atomic_store(&g_bad_readback, false);
    atomic_store(&g_send_grant, true);
    atomic_store(&g_publish_err, 0);
    atomic_store(&g_spy_load_mode, 0);
    atomic_store(&g_spy_load_block, false);

    boot(true, false, false, &s);
    xiaotai_live_binding_env_t env = xiaotai_live_binding_env_production(
        s, "AA:BB:CC:DD:EE:FF", 400U, 20U,
        spy_load, identity_binding_fixture.install,
        identity_binding_fixture.hold, identity_binding_fixture.release,
        observe_bind_state, NULL);
    env.on_expiry = observe_bind_expiry;
    assert(xiaotai_live_binding_configure(&env) == XIAOTAI_OK);

    /* Case 2a: concurrent reset_timeout(0) while BIND_RETRY is unlocked in check_login_identity() returning OK. */
    uint64_t g1 = 70U;
    assert(run_on_owner(start_cb, &g1) == XIAOTAI_OK);
    assert(xiaotai_live_binding_wait_idle(5000U) == XIAOTAI_OK);
    xiaotai_ui_binding_t b = {0};
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK && b.state == XIAOTAI_UI_BIND_SAVE_FAILED);

    atomic_store(&g_spy_load_mode, 1);
    atomic_store(&g_spy_load_block, true);
    action_arg_t ret = {.action = XIAOTAI_UI_BIND_RETRY, .generation = g1, .external = false};
    owner_call_t act = {0};
    start_on_owner_async(&act, action_cb, &ret);
    assert(xiaotai_signal_take(&g_load_entered, 3000U));
    xiaotai_live_binding_reset_timeout(0U);
    xiaotai_signal_give(&g_load_release);
    assert(wait_on_owner_async(&act) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK && b.state == XIAOTAI_UI_UNBOUND && b.generation == 0U);

    /* Case 2b: concurrent reset_timeout(0) + configure() while BIND_RETRY is unlocked in check_login_identity(). */
    atomic_store(&g_spy_load_mode, 0);
    assert(xiaotai_live_binding_wait_workers_idle(3000U) == XIAOTAI_OK);
    assert(xiaotai_live_binding_configure(&env) == XIAOTAI_OK);
    uint64_t g2 = 71U;
    assert(run_on_owner(start_cb, &g2) == XIAOTAI_OK);
    assert(xiaotai_live_binding_wait_idle(5000U) == XIAOTAI_OK);
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK && b.state == XIAOTAI_UI_BIND_SAVE_FAILED);

    atomic_store(&g_spy_load_mode, 1);
    atomic_store(&g_spy_load_block, true);
    ret.generation = g2;
    start_on_owner_async(&act, action_cb, &ret);
    assert(xiaotai_signal_take(&g_load_entered, 3000U));
    xiaotai_live_binding_reset_timeout(0U);
    assert(xiaotai_live_binding_configure(&env) == XIAOTAI_OK);
    xiaotai_signal_give(&g_load_release);
    assert(wait_on_owner_async(&act) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK && b.state == XIAOTAI_UI_UNBOUND && b.generation == 0U);

    atomic_store(&g_spy_load_mode, 0);
    atomic_store(&g_reject_commit, false);
    xiaotai_live_binding_reset();
    assert(xiaotai_cloud_service_session_destroy(&s) == XIAOTAI_OK);
    puts("  [pass] live_binding item2_bind_retry_recheck_after_unlock");
}

/* Item 4: xiaotai_live_binding_configure rejects close_pending and active unclosed session. */
static void test_item4_configure_rejects_close_pending_and_active_session(void)
{
    Session *s = NULL;
    atomic_store(&g_publishes, 0U);
    atomic_store(&g_drop_puback, true);
    atomic_store(&g_publish_err, 0);
    atomic_store(&g_reject_commit, false);
    atomic_store(&g_bad_readback, false);
    atomic_store(&g_send_grant, true);
    atomic_store(&g_hold_bind_close_busy, false);

    boot(true, false, true, &s);
    uint64_t g1 = 80U;
    assert(run_on_owner(start_cb, &g1) == XIAOTAI_OK);
    xiaotai_ui_binding_t b = wait_for_state(XIAOTAI_UI_BIND_PENDING_CONFIRM, 3000U);
    assert(b.state == XIAOTAI_UI_BIND_PENDING_CONFIRM);
    action_arg_t loc = {.action = XIAOTAI_UI_BIND_CONFIRM, .generation = g1, .external = false};
    assert(run_on_owner(action_cb, &loc) == XIAOTAI_OK);
    assert(xiaotai_live_binding_wait_idle(4000U) == XIAOTAI_OK);

    xiaotai_live_binding_env_t env2 = xiaotai_live_binding_env_production(
        s, "11:22:33:44:55:66", 400U, 20U,
        identity_binding_fixture.read, identity_binding_fixture.install,
        identity_binding_fixture.hold, identity_binding_fixture.release,
        observe_bind_state, NULL);
    /* Active unclosed guest session (receipt_retryable == true) must reject configure with BUSY. */
    assert(xiaotai_live_binding_configure(&env2) == XIAOTAI_ERR_BUSY);

    /* During WORK_CLOSE_BOUND backoff (busy == false, close_pending == true), configure must reject with BUSY. */
    atomic_store(&g_hold_bind_close_busy, true);
    atomic_store(&g_pause_close_backoff, true);
    assert(xiaotai_live_binding_close_bound() == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_close_backoff_entered, 3000U));
    assert(xiaotai_live_binding_wait_idle(0U) == XIAOTAI_OK);
    assert(xiaotai_live_binding_close_pending());
    assert(xiaotai_live_binding_configure(&env2) == XIAOTAI_ERR_BUSY);

    atomic_store(&g_hold_bind_close_busy, false);
    xiaotai_signal_give(&g_close_backoff_release);
    const int64_t dl = xiaotai_time_us() + 3000000LL;
    while (xiaotai_live_binding_close_pending() && xiaotai_time_us() < dl) xiaotai_delay_ms(5U);
    assert(!xiaotai_live_binding_close_pending());
    assert(xiaotai_live_binding_wait_idle(3000U) == XIAOTAI_OK);

    /* Once closed and idle, configure succeeds cleanly. */
    assert(xiaotai_live_binding_configure(&env2) == XIAOTAI_OK);

    xiaotai_live_binding_reset();
    assert(xiaotai_cloud_service_session_destroy(&s) == XIAOTAI_OK);
    puts("  [pass] live_binding item4_configure_rejects_close_pending_and_active_session");
}

/* Item 5: mark_unbound from BOUND with receipt_retryable == true must close worker's active session. */
static void test_item5_mark_unbound_closes_active_session(void)
{
    Session *s = NULL;
    atomic_store(&g_publishes, 0U);
    atomic_store(&g_logins, 0U);
    atomic_store(&g_drop_puback, true);
    atomic_store(&g_publish_err, 0);
    atomic_store(&g_reject_commit, false);
    atomic_store(&g_bad_readback, false);
    atomic_store(&g_send_grant, true);
    atomic_store(&g_hold_bind_close_busy, false);
    atomic_store(&g_bind_close_calls, 0U);
    atomic_store(&g_spy_load_mode, 0);
    atomic_store(&g_spy_load_block, false);

    boot(true, false, true, &s);
    xiaotai_live_binding_env_t env = xiaotai_live_binding_env_production(
        s, "AA:BB:CC:DD:EE:FF", 400U, 20U,
        spy_load, identity_binding_fixture.install,
        identity_binding_fixture.hold, identity_binding_fixture.release,
        observe_bind_state, NULL);
    env.require_local_confirm = true;
    assert(xiaotai_live_binding_configure(&env) == XIAOTAI_OK);

    uint64_t g1 = 90U;
    assert(run_on_owner(start_cb, &g1) == XIAOTAI_OK);
    xiaotai_ui_binding_t b = wait_for_state(XIAOTAI_UI_BIND_PENDING_CONFIRM, 3000U);
    assert(b.state == XIAOTAI_UI_BIND_PENDING_CONFIRM);
    action_arg_t loc = {.action = XIAOTAI_UI_BIND_CONFIRM, .generation = g1, .external = false};
    assert(run_on_owner(action_cb, &loc) == XIAOTAI_OK);
    assert(xiaotai_live_binding_wait_idle(4000U) == XIAOTAI_OK);
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK);
    assert(b.state == XIAOTAI_UI_BOUND && b.delivery == XIAOTAI_UI_DELIVERY_UNKNOWN);

    /* Confirm guest binding session is currently open on s (login returns BUSY). */
    xiaotai_cloud_service_login_fields login = {
        .identity = {.device_id = "live-dev-01", .device_key = "live-secret-01"},
        .fingerprint = "AA:BB:CC:DD:EE:FF",
    };
    assert(xiaotai_cloud_service_session_login(s, &login, 500U) == XIAOTAI_ERR_BUSY);

    /* Simulate identity invalidation -> mark_unbound() must schedule close of worker's open session. */
    atomic_store(&g_bind_close_calls, 0U);
    atomic_store(&g_spy_load_mode, 2);
    assert(xiaotai_live_binding_mark_unbound() == XIAOTAI_OK);
    assert(xiaotai_live_binding_wait_idle(3000U) == XIAOTAI_OK);
    assert(!xiaotai_live_binding_close_pending());
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK && b.state == XIAOTAI_UI_UNBOUND && b.generation == 0U);
    assert(atomic_load(&g_bind_close_calls) > 0U);

    /* Guest binding session must now be genuinely closed so session_login succeeds (not stranded BUSY). */
    assert(xiaotai_cloud_service_session_login(s, &login, 1000U) == XIAOTAI_OK);
    assert(atomic_load(&g_logins) == 1U);

    atomic_store(&g_spy_load_mode, 0);
    xiaotai_live_binding_reset();
    assert(xiaotai_cloud_service_session_destroy(&s) == XIAOTAI_OK);
    puts("  [pass] live_binding item5_mark_unbound_closes_active_session");
}

/* Item 6: WORK_CLOSE_BOUND backoff must NOT restore receipt_retryable after first_bind_close() ran. */
static void test_item6_close_bound_backoff_clears_receipt_retryable(void)
{
    Session *s = NULL;
    atomic_store(&g_publishes, 0U);
    atomic_store(&g_logins, 0U);
    atomic_store(&g_drop_puback, true);
    atomic_store(&g_publish_err, 0);
    atomic_store(&g_reject_commit, false);
    atomic_store(&g_bad_readback, false);
    atomic_store(&g_send_grant, true);
    atomic_store(&g_hold_bind_close_busy, false);
    atomic_store(&g_bind_close_calls, 0U);

    boot(true, false, true, &s);
    uint64_t g1 = 100U;
    assert(run_on_owner(start_cb, &g1) == XIAOTAI_OK);
    xiaotai_ui_binding_t b = wait_for_state(XIAOTAI_UI_BIND_PENDING_CONFIRM, 3000U);
    assert(b.state == XIAOTAI_UI_BIND_PENDING_CONFIRM);
    action_arg_t loc = {.action = XIAOTAI_UI_BIND_CONFIRM, .generation = g1, .external = false};
    assert(run_on_owner(action_cb, &loc) == XIAOTAI_OK);
    assert(xiaotai_live_binding_wait_idle(4000U) == XIAOTAI_OK);
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK);
    assert(b.state == XIAOTAI_UI_BOUND && b.delivery == XIAOTAI_UI_DELIVERY_UNKNOWN);

    /* Hold bind_close in BUSY and pause WORK_CLOSE_BOUND during its 20ms backoff. */
    atomic_store(&g_hold_bind_close_busy, true);
    atomic_store(&g_pause_close_backoff, true);
    assert(xiaotai_live_binding_close_bound() == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_close_backoff_entered, 3000U));
    assert(atomic_load(&g_bind_close_calls) > 0U);
    assert(xiaotai_live_binding_wait_idle(0U) == XIAOTAI_OK);
    assert(xiaotai_live_binding_close_pending());

    /* first_bind_close() already moved fb to FIRST_STOPPED & cleared ref: BIND_RETRY MUST fail INVALID_STATE
     * and MUST NOT clear close_pending. */
    action_arg_t ret = {.action = XIAOTAI_UI_BIND_RETRY, .generation = g1, .external = false};
    assert(run_on_owner(action_cb, &ret) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_live_binding_close_pending());

    atomic_store(&g_hold_bind_close_busy, false);
    xiaotai_signal_give(&g_close_backoff_release);
    const int64_t dl = xiaotai_time_us() + 3000000LL;
    while (xiaotai_live_binding_close_pending() && xiaotai_time_us() < dl) xiaotai_delay_ms(5U);
    assert(!xiaotai_live_binding_close_pending());
    assert(xiaotai_live_binding_wait_idle(3000U) == XIAOTAI_OK);

    xiaotai_live_binding_reset();
    assert(xiaotai_cloud_service_session_destroy(&s) == XIAOTAI_OK);
    puts("  [pass] live_binding item6_close_bound_backoff_clears_receipt_retryable");
}

/* Item 7: direct publish_state_locked normal transitions reset stale bind_reason (while keeping REMOTE_UNBIND on entering). */
static void test_item7_publish_normal_state_resets_stale_bind_reason(void)
{
    Session *s = NULL;
    atomic_store(&g_publishes, 0U);
    atomic_store(&g_drop_puback, false);
    atomic_store(&g_reject_commit, true);
    atomic_store(&g_bad_readback, false);
    atomic_store(&g_send_grant, true);
    atomic_store(&g_publish_err, 0);
    atomic_store(&g_block_report, false);
    atomic_store(&g_spy_load_mode, 0);
    atomic_store(&g_spy_load_block, false);
    atomic_store(&g_spy_login_block, false);
    atomic_store(&g_spy_login_fake_ok, true);

    boot(true, false, false, &s);
    xiaotai_live_binding_env_t env = xiaotai_live_binding_env_production(
        s, "AA:BB:CC:DD:EE:FF", 400U, 20U,
        spy_load, identity_binding_fixture.install,
        identity_binding_fixture.hold, identity_binding_fixture.release,
        observe_bind_state, NULL);
    env.service = make_spy_service();
    env.on_expiry = observe_bind_expiry;
    assert(xiaotai_live_binding_configure(&env) == XIAOTAI_OK);

    /* Part A: xiaotai_live_first_bind_start() resets stale failure bind_reason to NONE. */
    uint64_t g1 = 110U;
    assert(run_on_owner(start_cb, &g1) == XIAOTAI_OK);
    assert(xiaotai_live_binding_wait_idle(5000U) == XIAOTAI_OK);
    settle();
    assert(atomic_load(&g_last_bind_reason) == XIAOTAI_UI_BIND_REASON_NETWORK);

    atomic_store(&g_block_report, true);
    uint64_t g2 = 111U;
    assert(run_on_owner(start_cb, &g2) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_report_entered, 3000U));
    settle();
    assert(atomic_load(&g_last_bind_reason) == XIAOTAI_UI_BIND_REASON_NONE);
    atomic_store(&g_block_report, false);
    xiaotai_signal_give(&g_report_release);
    assert(xiaotai_live_binding_wait_idle(5000U) == XIAOTAI_OK);
    settle();
    /* Still SAVE_FAILED because g_bad_readback is true -> stale reason is NETWORK again. */
    assert(atomic_load(&g_last_bind_reason) == XIAOTAI_UI_BIND_REASON_NETWORK);

    /* Part B: XIAOTAI_UI_BIND_RETRY transitioning directly to BOUND resets stale bind_reason to NONE. */
    atomic_store(&g_spy_load_mode, 1);
    action_arg_t ret = {.action = XIAOTAI_UI_BIND_RETRY, .generation = g2, .external = false};
    assert(run_on_owner(action_cb, &ret) == XIAOTAI_OK);
    settle();
    xiaotai_ui_binding_t b = {0};
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK && b.state == XIAOTAI_UI_BOUND);
    assert(atomic_load(&g_last_bind_reason) == XIAOTAI_UI_BIND_REASON_NONE);

    /* Part C: xiaotai_live_binding_recover_login() resets stale bind_reason to NONE. */
    atomic_store(&g_spy_load_mode, 2);
    assert(xiaotai_live_binding_mark_unbound() == XIAOTAI_OK);
    atomic_store(&g_spy_load_mode, 0);
    uint64_t g3 = 112U;
    assert(run_on_owner(start_cb, &g3) == XIAOTAI_OK);
    assert(xiaotai_live_binding_wait_idle(5000U) == XIAOTAI_OK);
    settle();
    assert(atomic_load(&g_last_bind_reason) == XIAOTAI_UI_BIND_REASON_NETWORK);

    atomic_store(&g_spy_load_mode, 1);
    assert(run_on_owner(recover_cb, NULL) == XIAOTAI_OK);
    settle();
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK && b.state == XIAOTAI_UI_BOUND);
    assert(atomic_load(&g_last_bind_reason) == XIAOTAI_UI_BIND_REASON_NONE);

    /* Part D: entering remote-unbind flow still preserves XIAOTAI_UI_BIND_REASON_REMOTE_UNBIND
     * (suppressing empty-code WAITING callback in notify_state_owner). */
    xiaotai_live_binding_reset();
    env.rebind_generation = rebind_gen_one;
    env.identity_generation = rebind_gen_one;
    env.replace = dummy_replace_ok;
    env.recover = dummy_recover_ok;
    assert(xiaotai_live_binding_configure(&env) == XIAOTAI_OK);
    atomic_store(&g_spy_load_mode, 1);
    atomic_store(&g_state_events, 0U);
    atomic_store(&g_expiry_events, 0U);
    atomic_store(&g_block_report, true);
    uint64_t g4 = 1U;
    assert(run_on_owner(start_cb, &g4) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_report_entered, 3000U));
    settle();
    assert(atomic_load(&g_state_events) == 0U && atomic_load(&g_expiry_events) == 0U);
    atomic_store(&g_block_report, false);
    xiaotai_signal_give(&g_report_release);
    xiaotai_live_binding_reset();

    atomic_store(&g_spy_load_mode, 0);
    atomic_store(&g_spy_login_fake_ok, false);
    atomic_store(&g_reject_commit, false);
    assert(xiaotai_cloud_service_session_destroy(&s) == XIAOTAI_OK);
    puts("  [pass] live_binding item7_publish_normal_state_resets_stale_bind_reason");
}

/* Item 8: cancel before bind_worker runs first_bind_start() must skip network /report & MQTT open. */
static void test_item8_cancel_before_first_bind_start_skips_network(void)
{
    Session *s = NULL;
    atomic_store(&g_opens, 0U);
    atomic_store(&g_reports, 0U);
    atomic_store(&g_publishes, 0U);
    atomic_store(&g_send_grant, false);
    atomic_store(&g_bad_readback, true);
    atomic_store(&g_block_report, false);

    boot(true, false, false, &s);
    xiaotai_live_binding_env_t env = xiaotai_live_binding_env_production(
        s, "AA:BB:CC:DD:EE:FF", 400U, 5000U,
        identity_binding_fixture.read, identity_binding_fixture.install,
        identity_binding_fixture.hold, identity_binding_fixture.release,
        observe_bind_state, NULL);
    assert(xiaotai_live_binding_configure(&env) == XIAOTAI_OK);

    /* Start and cancel one quick attempt so bind_worker thread exists and enters its idle wait (ms == 50U). */
    uint64_t g1 = 120U;
    start_and_wait_for_code(g1);
    action_arg_t cancel1 = {.action = XIAOTAI_UI_BIND_CANCEL, .generation = g1, .external = false};
    assert(run_on_owner(action_cb, &cancel1) == XIAOTAI_OK);
    assert(xiaotai_live_binding_wait_idle(3000U) == XIAOTAI_OK);

    /* Pause bind_worker in its idle wait before queuing WORK_START + immediate BIND_CANCEL. */
    atomic_store(&g_pause_worker_idle, true);
    assert(xiaotai_signal_take(&g_worker_idle_entered, 3000U));

    const unsigned reports_before = atomic_load(&g_reports);
    const unsigned opens_before = atomic_load(&g_opens);
    uint64_t g2 = 121U;
    assert(run_on_owner(start_cb, &g2) == XIAOTAI_OK);
    action_arg_t cancel2 = {.action = XIAOTAI_UI_BIND_CANCEL, .generation = g2, .external = false};
    assert(run_on_owner(action_cb, &cancel2) == XIAOTAI_OK);

    /* Unpause bind_worker: it dequeues WORK_START, sees cancel_requested, and publishes UNBOUND with 0 network calls. */
    xiaotai_signal_give(&g_worker_idle_release);
    assert(xiaotai_live_binding_wait_idle(3000U) == XIAOTAI_OK);
    xiaotai_ui_binding_t b = {0};
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK && b.state == XIAOTAI_UI_UNBOUND && !b.code[0]);
    assert(atomic_load(&g_reports) == reports_before);
    assert(atomic_load(&g_opens) == opens_before);

    atomic_store(&g_bad_readback, false);
    xiaotai_live_binding_reset();
    assert(xiaotai_cloud_service_session_destroy(&s) == XIAOTAI_OK);
    puts("  [pass] live_binding item8_cancel_before_first_bind_start_skips_network");
}

static void test_confirm_transient_busy_retries_and_confirms(void)
{
    Session *s = NULL;
    atomic_store(&g_opens, 0U);
    atomic_store(&g_reports, 0U);
    atomic_store(&g_publishes, 0U);
    atomic_store(&g_send_grant, true);
    atomic_store(&g_drop_puback, false);
    atomic_store(&g_reject_commit, false);
    atomic_store(&g_bad_readback, false);
    atomic_store(&g_publish_err, 0);
    atomic_store(&g_confirm_calls, 0U);
    atomic_store(&g_confirm_busy_left, 2);

    boot(true, false, false, &s);
    first_service_t svc = *first_service_production();
    svc.confirm = spy_confirm_busy;
    xiaotai_live_binding_env_t env = xiaotai_live_binding_env_production(
        s, "AA:BB:CC:DD:EE:FF", 400U, 5000U,
        identity_binding_fixture.read, identity_binding_fixture.install,
        identity_binding_fixture.hold, identity_binding_fixture.release,
        observe_bind_state, NULL);
    env.service = &svc;
    assert(xiaotai_live_binding_configure(&env) == XIAOTAI_OK);

    uint64_t g1 = 130U;
    assert(run_on_owner(start_cb, &g1) == XIAOTAI_OK);
    assert(xiaotai_live_binding_wait_idle(5000U) == XIAOTAI_OK);
    settle();

    xiaotai_ui_binding_t b = {0};
    assert(xiaotai_live_binding_state(&b) == XIAOTAI_OK);
    assert(atomic_load(&g_confirm_calls) == 3U);
    assert(b.state == XIAOTAI_UI_BOUND && b.delivery == XIAOTAI_UI_DELIVERY_CONFIRMED);
    assert(!xiaotai_live_binding_close_pending());

    /* Guest binding session must be closed so subsequent cloud login succeeds. */
    xiaotai_cloud_service_login_fields login = {.fingerprint = "AA:BB:CC:DD:EE:FF"};
    assert(identity_binding_fixture.read(login.identity.device_id, sizeof login.identity.device_id,
                                         login.identity.device_key, sizeof login.identity.device_key) == XIAOTAI_OK);
    assert(xiaotai_cloud_service_session_login(s, &login, 500U) == XIAOTAI_OK);

    xiaotai_live_binding_reset();
    assert(xiaotai_cloud_service_session_destroy(&s) == XIAOTAI_OK);
    puts("  [pass] live_binding confirm_transient_busy_retries_and_confirms");
}

int main(int argc, char **argv)
{
    assert(xiaotai_signal_init(&g_settled) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_report_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_report_release) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_sync_init_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_sync_init_release) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_close_backoff_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_close_backoff_release) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_worker_idle_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_worker_idle_release) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_login_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_login_release) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_load_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_load_release) == XIAOTAI_OK);

    const char *only = argc == 2 ? argv[1] : NULL;
    if (only) {
        if (strcmp(only, "item3a") == 0) test_item3a_ensure_sync_partial_init_rollback();
        else if (strcmp(only, "item3b") == 0) test_item3b_ensure_sync_cold_start_race();
        else if (strcmp(only, "item1") == 0) test_item1_recover_login_concurrency_and_close_pending();
        else if (strcmp(only, "item2") == 0) test_item2_bind_retry_recheck_after_unlock();
        else if (strcmp(only, "item4") == 0) test_item4_configure_rejects_close_pending_and_active_session();
        else if (strcmp(only, "item5") == 0) test_item5_mark_unbound_closes_active_session();
        else if (strcmp(only, "item6") == 0) test_item6_close_bound_backoff_clears_receipt_retryable();
        else if (strcmp(only, "item7") == 0) test_item7_publish_normal_state_resets_stale_bind_reason();
        else if (strcmp(only, "item8") == 0) test_item8_cancel_before_first_bind_start_skips_network();
        else if (strcmp(only, "confirm_busy") == 0) test_confirm_transient_busy_retries_and_confirms();
        else {
            fprintf(stderr, "unknown test case: %s\n", only);
            return 2;
        }
        if (strcmp(only, "item3a") != 0) xiaotai_live_binding_reset();
        xiaotai_framework_reset();
        goto cleanup;
    }

    /* Item 3 cold-start tests MUST run before any other test initializes s_bind sync primitives. */
    test_item3a_ensure_sync_partial_init_rollback();
    test_item3b_ensure_sync_cold_start_race();

    atomic_store(&g_has_external_ram, false);
    test_default_auto_bind_without_local_confirm();
    test_default_auto_bind_save_failed_retry_and_waiting_cancel();
    test_cancel_ends_a_blocked_receive();
    assert(!xiaotai_signal_init(&backoff));
    test_cancel_during_report_never_exposes_late_code();
    test_reset_interrupts_close();
    xiaotai_signal_deinit(&backoff);
    test_default_auto_bind_unknown_delivery_not_sent_and_reboot_login();
    atomic_store(&g_has_external_ram, true);
    test_optin_local_confirm_happy_path_and_external_rejection();
    atomic_store(&g_has_external_ram, false);
    test_optin_local_confirm_save_failed_and_cancel_and_retry();
    test_optin_local_confirm_unknown_delivery_retry_and_power_loss_reboot_login();
    test_p0_5_reset_timeout_while_worker_blocked_in_slow_call();
    test_p0_3_not_sent_receipt_retry_and_close();
    test_c5_2_close_bound_busy_over_1s_never_abandons();
    test_item1_recover_login_concurrency_and_close_pending();
    test_item2_bind_retry_recheck_after_unlock();
    test_item4_configure_rejects_close_pending_and_active_session();
    test_item5_mark_unbound_closes_active_session();
    test_item6_close_bound_backoff_clears_receipt_retryable();
    test_item7_publish_normal_state_resets_stale_bind_reason();
    test_item8_cancel_before_first_bind_start_skips_network();
    test_confirm_transient_busy_retries_and_confirms();
    assert(atomic_load(&g_live_bind_task_creates) > 0U);
    assert(atomic_load(&g_live_bind_noext_creates) > 0U);
    assert(atomic_load(&g_live_bind_ext_creates) > 0U);
    assert(atomic_load(&g_bulk_large_callocs) > 0U);
    assert(atomic_load(&g_internal_header_callocs) > 0U);
    xiaotai_live_binding_reset();
    xiaotai_framework_reset();

cleanup:
    xiaotai_signal_deinit(&g_load_release);
    xiaotai_signal_deinit(&g_load_entered);
    xiaotai_signal_deinit(&g_login_release);
    xiaotai_signal_deinit(&g_login_entered);
    xiaotai_signal_deinit(&g_worker_idle_release);
    xiaotai_signal_deinit(&g_worker_idle_entered);
    xiaotai_signal_deinit(&g_close_backoff_release);
    xiaotai_signal_deinit(&g_close_backoff_entered);
    xiaotai_signal_deinit(&g_sync_init_release);
    xiaotai_signal_deinit(&g_sync_init_entered);
    xiaotai_signal_deinit(&g_report_release);
    xiaotai_signal_deinit(&g_report_entered);
    xiaotai_signal_deinit(&g_settled);
    puts("live_binding: OK");
    return 0;
}
