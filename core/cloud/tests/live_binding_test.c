// SPDX-License-Identifier: MIT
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
static atomic_bool stretch_close;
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
static xiaotai_signal_t g_settled, g_report_entered, g_report_release;
static const char k_grant[] =
    "{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"live-dev-01\",\"device_key\":\"live-secret-01\"}}";

static void observe_bind_state(const xiaotai_ui_binding_t *binding, void *ctx)
{
    (void)ctx;
    if (!binding) return;
    if (binding->state == XIAOTAI_UI_BIND_PENDING_CONFIRM) atomic_store(&g_saw_pending_confirm, true);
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

xiaotai_err_t __real_xiaotai_signal_init(xiaotai_signal_t *);
xiaotai_err_t __wrap_xiaotai_signal_init(xiaotai_signal_t *sig)
{
    assert((uintptr_t)sig < bulk_start || (uintptr_t)sig >= bulk_end);
    return __real_xiaotai_signal_init(sig);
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

int main(void)
{
    assert(xiaotai_signal_init(&g_settled) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_report_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_report_release) == XIAOTAI_OK);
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
    assert(atomic_load(&g_live_bind_task_creates) > 0U);
    assert(atomic_load(&g_live_bind_noext_creates) > 0U);
    assert(atomic_load(&g_live_bind_ext_creates) > 0U);
    assert(atomic_load(&g_bulk_large_callocs) > 0U);
    assert(atomic_load(&g_internal_header_callocs) > 0U);
    xiaotai_live_binding_reset();
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&g_report_release);
    xiaotai_signal_deinit(&g_report_entered);
    xiaotai_signal_deinit(&g_settled);
    puts("live_binding: OK");
    return 0;
}
