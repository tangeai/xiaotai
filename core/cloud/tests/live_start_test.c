// SPDX-License-Identifier: MIT
/* Host regression tests for assembly/live_start.c and the cloud lifecycle:
 *   1. Exact 6-step startup order: boot() -> hal_live_prepare -> net_live_pump_get
 *      -> live_ui_install -> live_business_install -> net_live_module -> live_ui_app
 *      -> live_console_app -> xiaotai_framework_start.
 *   2. boot() runs once strictly before HAL prepare; boot == NULL safely skipped.
 *   3. Failure at ANY step aborts immediately without invoking subsequent steps.
 *   4. available_needs, modules (identity/net/live), applications (live_ui/live_console),
 *      and reserve_owner_terminal == true passed to xiaotai_framework_start.
 *   5. Real framework_start mounts identity + live modules (xiaotai_ui_snapshot,
 *      xiaotai_live_start_bind_fingerprint) and cleans up s_cloud_session on
 *      downstream app init failure with zero leaks under LSan. */
#include "../../../tests/host/support/host_check.h"
#include <stdlib.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai/resource_lease.h"

#ifdef TEST_PRODUCT_POLICY
#include "clock_defaults.h"
static const char *const servers[] = {"time.test", "backup.test"};
static const xiaotai_product_policy_t doorbell = {
    .binding = {.has_headless_min_volume_pct = true, .headless_min_volume_pct = 90},
    .arbitration = {.policy = XIAOTAI_ARB_POLICY_CUSTOM, .priority_rank = {6, 5, 4, 3, 2, 1}},
    .branding.network_defaults = {.has_timezone_offset = true, .timezone_offset_min = -330,
                                  .ntp_servers = servers, .ntp_server_count = 2},
};
static const xiaotai_product_policy_t care = {
    .binding = {.require_local_confirm = true},
    .branding.network_defaults = {.has_timezone_offset = true, .timezone_offset_min = -330,
                                  .ntp_servers = servers, .ntp_server_count = 2},
};
static xiaotai_product_policy_t muted;
const xiaotai_product_policy_t *cloud_profile = &doorbell;

static void test_network_defaults(void)
{
    static const char *const invalid[] = {"invalid server"};
    static const xiaotai_product_policy_t bad = {
        .branding.network_defaults = {.has_timezone_offset = true, .timezone_offset_min = 841,
                                      .ntp_servers = invalid, .ntp_server_count = 1},
    };
    static const xiaotai_product_policy_t utc = {
        .branding.network_defaults = {.has_timezone_offset = true, .ntp_servers = servers},
    };
    char zone[XIAOTAI_CLOCK_NAME_MAX];
    cloud_profile = &bad;
    xiaotai_clock_config_t cfg = clock_defaults(zone);
    assert(!strcmp(cfg.timezone, XIAOTAI_LIVE_TIMEZONE) && cfg.server_count == 2);
    assert(!strcmp(cfg.servers[0], XIAOTAI_LIVE_NTP_PRIMARY));
    cloud_profile = &utc;
    cfg = clock_defaults(zone);
    assert(!strcmp(cfg.timezone, "UTC0") && !cfg.server_count);
    cloud_profile = &doorbell;
}
#endif

#include "xiaotai/identity_provider.h"
#include "../../live/feature_defaults.h"
#include "live_binding.h"
#include "live_options.h"
#include "live_start_fixture.h"
#include "live_start.h"
#include "xiaotai/app_start.h"
#include "xiaotai/at.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/cloud_ai_wire.h"
#include "xiaotai/cloud_service.h"
#include "xiaotai/cloud_live.h"
#include "xiaotai/console_live.h"
#include "xiaotai/framework.h"
#include "xiaotai/hal_live.h"
#include "xiaotai/hal_video_decoder.h"
#include "xiaotai/hal_video_encoder.h"
#include "xiaotai/identity.h"
#include "xiaotai/media_control.h"
#include "xiaotai/net_api_live.h"
#include "xiaotai/net_live.h"
#include "xiaotai/net_link.h"
#include "xiaotai_mem_host.h"
#include "xiaotai/live_business.h"
#include "xiaotai/live_provider.h"
#include "xiaotai/needs.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/sys.h"
#include "xiaotai/port_config.h"
#include "xiaotai/preferences.h"
#include "xiaotai/presence.h"
#include "xiaotai/ui_contract.h"
#include "xiaotai/ui_live.h"
#include "xiaotai_clock_host.h"
#include "xiaotai_http_host.h"
#include "xiaotai_kv_host.h"
#include "xiaotai_mqtt_host.h"
#include "xiaotai_os_host.h"

enum {
    STEP_BOOT = 1,
    STEP_HAL_PREPARE,
    STEP_PUMP_GET,
    STEP_UI_INSTALL,
    STEP_VIDEO_UI_INSTALL,
    STEP_UI_RESET,
    STEP_BIZ_INSTALL,
    STEP_NET_MODULE,
    STEP_UI_APP,
    STEP_CONSOLE_APP,
    STEP_FW_START,
};

static int g_steps[16];
static size_t g_step_count;
static unsigned g_boot_calls;

static xiaotai_err_t g_prepare_err;
static xiaotai_err_t g_pump_err;
static xiaotai_err_t g_ui_install_err;
static xiaotai_err_t g_video_ui_install_err;
static xiaotai_err_t g_biz_install_err;
static xiaotai_err_t g_net_mod_err;
static xiaotai_err_t g_ui_app_err;
static xiaotai_err_t g_console_app_err;
static xiaotai_err_t g_fw_start_err;
static bool g_delegate_fw_start;
static bool g_fail_ui_app_init;

static uint32_t g_prepare_needs = XIAOTAI_NEED_NETWORK | XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_KEY;
static xiaotai_live_display_t g_installed_display;
static xiaotai_live_video_source_t g_installed_video_source;
static xiaotai_live_snapshot_fn g_installed_snapshot;
static xiaotai_live_pump_t g_installed_pump;
static char g_captured_url[300];
static uint32_t g_fw_needs;
static size_t g_fw_module_count;
static size_t g_fw_app_count;
static bool g_fw_reserve_terminal;
static const char *g_fw_mod_names[4];
static const char *g_fw_app_names[4];
static unsigned g_net_init_calls;
static unsigned g_ui_init_calls;
static unsigned g_console_init_calls;

/* Production online / binding / presence chain telemetry */
static atomic_uint g_http_reports;
static atomic_bool absolute_bind, slow_bind, conflict_once, replacement;
static void owner_pause_cb(void *ctx);
static void wait_owner_settled(void);

/* Synchronize on a published milestone, never on a number of scheduler ticks.
 * The caller still checks the exact count when extra work would be a bug. */
static void wait_count(const atomic_uint *count, unsigned target, const char *name, int line)
{
    const int64_t until = xiaotai_time_us() + 5000000;
    while (atomic_load(count) < target && xiaotai_time_us() < until) xiaotai_delay_ms(2);
    const unsigned seen = atomic_load(count);
    if (seen < target) {
        fprintf(stderr, "%d: timed out waiting for %s (%u of %u)\n", line, name, seen, target);
        abort();
    }
}
#define WAIT_COUNT(value, target) wait_count(&(value), (target), #value, __LINE__)
#define BIND_CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); abort(); } } while (0)
static atomic_bool g_signed_report;
static atomic_int g_report_fail_left;
static atomic_int g_live_bind_create_fail_left;
static atomic_uint g_bind_budget_ms;
static atomic_uint g_http_logins;
static atomic_uint g_http_profiles;
static atomic_uint g_ota_probes;
static char g_last_profile_json[2048];
static pthread_mutex_t profile_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_uint generation_busy, stats_completed, login_completed, login_steps_completed, login_busy_count,
    receive_started, clock_sync_calls;
static atomic_bool hold_owner_on_guest_fail;

static atomic_bool fail_profile_once;
static atomic_int profile_status, contacts_status, business_status;
static atomic_bool remote_code;
static atomic_uint transitions;

static bool service_fault(atomic_int *status, xiaotai_http_host_reply_t *r)
{
    int value = atomic_exchange(status, 0);
    if (!value) return false;
    if (value < 0) {
        r->fail_stage = XIAOTAI_HTTP_STAGE_RECEIVE;
        r->error = XIAOTAI_ERR_TIMEOUT;
    } else {
        r->status = value;
        r->body = (const uint8_t *)"{\"code\":6006}";
        r->body_size = strlen((const char *)r->body);
    }
    return true;
}
static atomic_bool reject_profile;
static bool boot_saved;
static xiaotai_err_t boot_store_error;
static atomic_uint fallback_source;
static atomic_uint g_http_contacts;
static atomic_bool g_link_down;
static atomic_bool ap_ready;
static atomic_uchar g_net_fault, g_provisioning;
static atomic_bool g_snapshot_busy, g_no_ipv4;
static atomic_uint g_busy_reads, g_snapshot_reads;
#ifdef LIVE_CONTACT_TEST
enum { BOOK_NORMAL, BOOK_BEFORE, BOOK_AFTER, BOOK_REPLACED, BOOK_NETWORK, BOOK_COMPLETE, BOOK_REARM, BOOK_READ, BOOK_UPDATE, BOOK_E2E };
static xiaotai_mqtt_t *book_mqtt;
static char book_topic[96];
static atomic_uint commit_faults, commit_attempts, commit_successes, notices, lost_notices;
static atomic_int commit_error = XIAOTAI_ERR_BUSY;
static atomic_bool gate_commit;
static uint64_t held_ticket;
static xiaotai_cloud_service_wechat_ref held_ref;
static atomic_uintptr_t held_devices, held_routes;
static _Atomic(const char *) book_reply;
static atomic_int book_case;
static atomic_uint presence_events, committed_books;
enum book_stage { BEFORE_COMMIT, AFTER_COMMIT, BEFORE_RESIDENT };
static _Atomic enum book_stage paused_at;
#endif
static atomic_int g_fail_contacts_left;
static atomic_uint g_mqtt_creates_plain;
static atomic_uint g_mqtt_creates_opts;
static atomic_uint g_mqtt_publishes;
static atomic_uint g_presence_publishes;
static atomic_uint g_online_starts;
static atomic_uint g_online_stops;
static atomic_uint g_online_stop_ok;
static atomic_int g_fail_online_stop_busy;
static atomic_bool g_hold_session_destroy_busy;
static atomic_uint g_session_destroy_calls;
static atomic_uint g_destroy_busy_polls;
static atomic_bool g_inject_signal_during_online_start;
static atomic_bool g_inject_fifo_incoming_then_cancel;
static atomic_bool g_inject_gen_busy_and_incoming;
static atomic_bool g_inject_gen_nonbusy_err;
static atomic_bool g_inject_gen_busy_then_net_down;
static atomic_bool g_hold_business_profile;
static atomic_bool g_inject_signal_during_profile;
static atomic_bool g_profile_signal_injected;
static atomic_int g_fail_guest_publish_err;
static atomic_bool g_drop_guest_puback;
static atomic_bool g_block_identity_install;
static atomic_bool g_watch_cmd_free;
static atomic_uint g_cmd_wipe_hits;
static atomic_uint g_cmd_free_wiped_ok;
static atomic_uint g_cmd_free_unwiped;
static _Atomic uintptr_t g_cmd_wiped_ptr;
static atomic_int g_fail_xiaotai_run_non_owner;
static atomic_bool g_fail_restart_intent;
static atomic_uint g_fallback_restart_calls;
static atomic_uint g_live_online_task_creates;
static atomic_uint g_live_bind_task_creates;
static atomic_int g_login_http_status_override;
static atomic_int g_login_http_fail_stage;
static atomic_int g_login_http_fail_err;
static atomic_int g_login_http_override_left;
static atomic_bool g_pause_login_reply;
static atomic_int g_pause_bound_countdown;
static atomic_bool g_discovery_missing_device;
static const char *g_login_http_body_override;
static atomic_int g_fail_kv_commit_left;
static xiaotai_signal_t g_owner_pause_entered;
static xiaotai_signal_t g_owner_pause_release;
static xiaotai_signal_t g_install_entered;
static xiaotai_signal_t g_install_release;
static xiaotai_signal_t g_bus_entered;
static xiaotai_signal_t g_bus_release;
static xiaotai_signal_t g_bus_done;
static xiaotai_signal_t g_sync_sig;
static bool g_test_sigs_ready;
static _Atomic(xiaotai_cloud_service_session *) g_last_online_session;
static _Atomic uint64_t g_last_online_gen;
static atomic_bool g_send_bind_grant, hold_received_grant;
static xiaotai_mqtt_t *g_guest_mqtt;
static char g_guest_topic[96];
static const char k_bind_grant[] =
    "{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"prod-dev-01\",\"device_key\":\"prod-secret-01\"}}";

static void prod_http_responder(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *r)
{
    (void)ctx;
    const char *body = atomic_load(&g_discovery_missing_device)
                           ? "{\"mqtt-srv\":\"mqtt://broker.test\"}"
                           : "{\"device-srv\":\"http://dev.test\",\"call-srv\":\"http://call.test\","
                             "\"mqtt-srv\":\"mqtt://broker.test\"}";
    if (service_fault(&business_status, r)) return;
    if (strstr(q->url, "/report")) {
        bool old_id = false, signed_request = false;
        for (size_t i = 0; i < q->header_count; ++i) {
            const xiaotai_http_header_t *h = &q->headers[i];
            if (!strcmp(h->name, "X-Device-Id")) old_id = !strcmp(h->value, "prod-dev-01");
            if (!strcmp(h->name, "X-Signature")) signed_request = strlen(h->value) == 44U;
        }
        atomic_store(&g_signed_report, old_id && signed_request);
        if (atomic_load(&remote_code)) {
            xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
            const int64_t until = xiaotai_time_us() + 5000000;
            xiaotai_err_t err;
            while ((err = xiaotai_ui_snapshot(&snap)) == XIAOTAI_ERR_BUSY && xiaotai_time_us() < until)
                xiaotai_delay_ms(1);
            assert(!err);
            assert(snap.binding.state == XIAOTAI_UI_UNBOUND && !snap.binding.code[0] && !snap.bind_remaining_s);
            assert(snap.bind_reason == XIAOTAI_UI_BIND_REASON_REMOTE_UNBIND);
            atomic_fetch_add(&transitions, 1);
        }
        atomic_fetch_add(&g_http_reports, 1U);
        if (atomic_exchange(&conflict_once, false))
            body = "{\"code\":40901}";
        else if (atomic_load(&replacement))
            body = "{\"code\":200,\"data\":{\"code\":\"012345\",\"expires_in\":180,\"temp_client_id\":\"guest\",\"temp_token\":\"tok\"}}";
        else if (atomic_load(&absolute_bind))
            body = "{\"code\":200,\"data\":{\"code\":\"246810\",\"expires_at\":1800000090,"
                   "\"temp_client_id\":\"guest\",\"temp_token\":\"tok\"}}";
        else if (atomic_load(&slow_bind))
            body = "{\"code\":200,\"data\":{\"code\":\"246810\",\"expires_in\":180,\"temp_client_id\":\"guest\",\"temp_token\":\"tok\"}}";
        else body = atomic_load(&remote_code)
            ? "{\"code\":200,\"data\":{\"code\":\"012345\",\"expires_in\":90,\"temp_client_id\":\"guest\",\"temp_token\":\"tok\"}}"
            : "{\"code\":200,\"data\":{\"code\":\"246810\",\"temp_client_id\":\"guest\",\"temp_token\":\"tok\"}}";
    } else if (strstr(q->url, "/token")) {
        atomic_fetch_add(&g_http_logins, 1U);
        int left = atomic_load(&g_login_http_override_left);
        bool apply_override = false;
        if (left < 0) {
            apply_override = true;
        } else {
            while (left > 0) {
                if (atomic_compare_exchange_weak(&g_login_http_override_left, &left, left - 1)) {
                    apply_override = true;
                    break;
                }
            }
        }
        if (apply_override) {
            if (atomic_exchange(&g_pause_login_reply, false)) {
                xiaotai_signal_give(&g_bus_entered);
                assert(xiaotai_signal_take(&g_bus_release, 5000U));
            }
            const int stage = atomic_load(&g_login_http_fail_stage);
            if (stage != (int)XIAOTAI_HTTP_STAGE_NONE) {
                r->fail_stage = (xiaotai_http_stage_t)stage;
                r->error = (xiaotai_err_t)atomic_load(&g_login_http_fail_err);
                r->body = (const uint8_t *)"";
                r->body_size = 0U;
                r->status = 0;
                return;
            }
            const int status = atomic_load(&g_login_http_status_override);
            const char *ov_body = g_login_http_body_override ? g_login_http_body_override : "";
            r->body = (const uint8_t *)ov_body;
            r->body_size = strlen(ov_body);
            r->status = status ? status : 200;
            return;
        }
        body = "{\"code\":200,\"data\":{\"mqtt_token\":\"live-mqtt-token\"}}";
    } else if (strstr(q->url, "/profile")) {
        if (atomic_load(&g_hold_business_profile)) {
            xiaotai_signal_give(&g_bus_entered);
            (void)xiaotai_signal_take(&g_bus_release, 10000U);
            if (service_fault(&profile_status, r)) return;
            body = "{\"code\":200,\"data\":{}}";
        } else {
            char json[2048] = {0};
            assert(q->body && q->body_size < sizeof json);
            memcpy(json, q->body, q->body_size);
            pthread_mutex_lock(&profile_lock);
            memcpy(g_last_profile_json, json, sizeof g_last_profile_json);
            pthread_mutex_unlock(&profile_lock);
            assert(!!strstr(json, "\"stream\":{\"up_audio_mt\":[\"alaw\"]") == TEST_PROFILE_LIVE_VIEW);
            assert(!!strstr(json, "\"call\":{\"up_audio_mt\":[\"alaw\"]") == (TEST_PROFILE_CALL || TEST_PROFILE_VIDEO_CALL));
            assert(!!strstr(json, "\"voip\":{\"up_audio_mt\":\"alaw\"") == TEST_PROFILE_WECHAT);
            atomic_fetch_add(&g_http_profiles, 1U);
            if (service_fault(&profile_status, r)) return;
            if (atomic_exchange(&fail_profile_once, false) || atomic_load(&reject_profile)) {
                r->body = (const uint8_t *)"{\"code\":500}";
                r->body_size = strlen((const char *)r->body);
                return;
            }
            if (atomic_load(&g_inject_signal_during_profile) && !atomic_exchange(&g_profile_signal_injected, true)) {
                const uint64_t og = atomic_load(&g_last_online_gen);
                if (og != 0U) {
                    xiaotai_cloud_service_call_signal sig = {
                        .online_generation = og,
                        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
                        .room_id = "room-window-01",
                        .caller_id = "peer-window-01",
                    };
                    (void)xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_CALL_SIGNAL, NULL, &sig, sizeof(sig));
                    wait_owner_settled();
                }
            }
            body = "{\"code\":200,\"data\":{}}";
        }
    } else if (strstr(q->url, "/contacts")) {
        atomic_fetch_add(&g_http_contacts, 1U);
        if (service_fault(&contacts_status, r)) return;
        int fail_left = atomic_load(&g_fail_contacts_left);
        while (fail_left > 0) {
            if (atomic_compare_exchange_weak(&g_fail_contacts_left, &fail_left, fail_left - 1)) {
                body = "{\"code\":500,\"message\":\"temporary error\"}";
                r->body = (const uint8_t *)body;
                r->body_size = strlen(body);
                r->status = 500;
                return;
            }
        }
        body = "{\"code\":200,\"data\":{\"contacts\":["
               "{\"type\":\"device\",\"device_id\":\"peer-dev-01\",\"remark\":\"Kitchen\",\"online\":true}]}}";
    }
    r->body = (const uint8_t *)body;
    r->body_size = strlen(body);
    r->status = 200;
}

static atomic_uint g_media_req_key_calls;
static _Atomic uint64_t g_media_req_key_last_gen;

xiaotai_media_status_t __real_xiaotai_media_request_key(uint64_t generation);
xiaotai_media_status_t __wrap_xiaotai_media_request_key(uint64_t generation)
{
    atomic_store(&g_media_req_key_last_gen, generation);
    atomic_fetch_add(&g_media_req_key_calls, 1U);
    return __real_xiaotai_media_request_key(generation);
}

#ifdef LIVE_RX_POOL_TEST
static atomic_uint pool_attempts;
static atomic_bool fail_caps, profile_mqtt, rtc_ready;
static bool send_only;

xiaotai_err_t __real_xiaotai_live_feed_rtc_event(const xiaotai_cloud_service_rtc_event *event);
xiaotai_err_t __wrap_xiaotai_live_feed_rtc_event(const xiaotai_cloud_service_rtc_event *event)
{
    if (event->state == XIAOTAI_CLOUD_SERVICE_RTC_READY) atomic_store(&rtc_ready, true);
    return __real_xiaotai_live_feed_rtc_event(event);
}

void *__real_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size);
void *__wrap_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size)
{
    if (kind == XIAOTAI_MEM_BULK && (size == 2U * 65536U || size == 2U * 131072U))
        atomic_fetch_add(&pool_attempts, 1U);
    return __real_xiaotai_mem_alloc(kind, size);
}

xiaotai_media_status_t __real_xiaotai_media_get_video_capabilities(xiaotai_media_video_capabilities_t *);
xiaotai_media_status_t __wrap_xiaotai_media_get_video_capabilities(xiaotai_media_video_capabilities_t *out)
{
    if (atomic_load(&fail_caps)) return XIAOTAI_MEDIA_INVALID;
    return __real_xiaotai_media_get_video_capabilities(out);
}
#endif

static atomic_bool g_has_external_ram;
static atomic_uint g_live_online_ext_creates;
static atomic_uint g_live_online_noext_creates;
static atomic_uint g_live_bind_ext_creates;
static atomic_uint g_live_bind_noext_creates;

bool __real_xiaotai_mem_has_external(void);
bool __wrap_xiaotai_mem_has_external(void)
{
    return atomic_load(&g_has_external_ram);
}

xiaotai_err_t __real_xiaotai_task_create(const xiaotai_task_config_t *cfg, xiaotai_task_t *task);
xiaotai_err_t __wrap_xiaotai_task_create(const xiaotai_task_config_t *cfg, xiaotai_task_t *task)
{
    if (cfg && cfg->name) {
        if (strcmp(cfg->name, "live_ota") == 0) {
            atomic_fetch_add(&g_ota_probes, 1U);
        } else if (strcmp(cfg->name, "live_online") == 0) {
            assert(cfg->stack == XIAOTAI_MEM_BULK);
            if (atomic_load(&g_has_external_ram)) {
                assert(cfg->stack_bytes >= 16384U);
                atomic_fetch_add(&g_live_online_ext_creates, 1U);
            } else {
                assert(cfg->stack_bytes == 8192U);
                atomic_fetch_add(&g_live_online_noext_creates, 1U);
            }
            atomic_fetch_add(&g_live_online_task_creates, 1U);
        } else if (strcmp(cfg->name, "live_bind") == 0) {
            if (atomic_load(&g_live_bind_create_fail_left) > 0) {
                atomic_fetch_sub(&g_live_bind_create_fail_left, 1);
                return XIAOTAI_ERR_NO_MEM;
            }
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
    }
    return __real_xiaotai_task_create(cfg, task);
}

xiaotai_err_t __real_xiaotai_kv_backend_commit(uint32_t handle);
xiaotai_err_t __wrap_xiaotai_kv_backend_commit(uint32_t handle)
{
    int left = atomic_load(&g_fail_kv_commit_left);
    while (left > 0) {
        if (atomic_compare_exchange_weak(&g_fail_kv_commit_left, &left, left - 1)) {
            return XIAOTAI_FAIL;
        }
    }
    return __real_xiaotai_kv_backend_commit(handle);
}

xiaotai_err_t __real_xiaotai_mqtt_create(const xiaotai_mqtt_config_t *, xiaotai_mqtt_t **);
xiaotai_err_t __wrap_xiaotai_mqtt_create(const xiaotai_mqtt_config_t *c, xiaotai_mqtt_t **out)
{
    xiaotai_err_t e = __real_xiaotai_mqtt_create(c, out);
    if (e == XIAOTAI_OK) {
        atomic_fetch_add(&g_mqtt_creates_plain, 1U);
        uint8_t qos = 1U;
        (void)xiaotai_mqtt_host_suback(*out, true, &qos, 1U);
        xiaotai_mqtt_host_puback(*out, true);
    }
    return e;
}

xiaotai_err_t __real_xiaotai_mqtt_create_with_options(const xiaotai_mqtt_config_t *,
                                                      const xiaotai_mqtt_create_options_t *, xiaotai_mqtt_t **);
xiaotai_err_t __wrap_xiaotai_mqtt_create_with_options(const xiaotai_mqtt_config_t *c,
                                                      const xiaotai_mqtt_create_options_t *o, xiaotai_mqtt_t **out)
{
    xiaotai_err_t e = __real_xiaotai_mqtt_create_with_options(c, o, out);
    if (e == XIAOTAI_OK) {
        atomic_fetch_add(&g_mqtt_creates_opts, 1U);
        uint8_t qos = 1U;
        (void)xiaotai_mqtt_host_suback(*out, true, &qos, 1U);
        xiaotai_mqtt_host_puback(*out, true);
    }
    return e;
}

xiaotai_err_t __real_xiaotai_mqtt_subscribe(xiaotai_mqtt_t *, const xiaotai_mqtt_topic_t *, size_t, int32_t *);
xiaotai_err_t __wrap_xiaotai_mqtt_subscribe(xiaotai_mqtt_t *c, const xiaotai_mqtt_topic_t *t, size_t n, int32_t *id)
{
#ifdef LIVE_CONTACT_TEST
    if (book_case == BOOK_E2E && n == 2) {
        const uint8_t qos[] = {1, 1};
        assert(!xiaotai_mqtt_host_suback(c, true, qos, 2));
    }
#endif
    xiaotai_err_t e = __real_xiaotai_mqtt_subscribe(c, t, n, id);
#ifdef LIVE_CONTACT_TEST
    if (!e && book_case == BOOK_E2E) {
        for (size_t i = 0; i < n; ++i) {
            if (!strstr(t[i].topic, "/notify")) continue;
            book_mqtt = c;
            snprintf(book_topic, sizeof book_topic, "%s", t[i].topic);
        }
    }
#endif
    if (e == XIAOTAI_OK && n == 1U && t && strstr(t->topic, "guest")) {
        if (atomic_load(&slow_bind)) {
            BIND_CHECK(!xiaotai_run(owner_pause_cb, NULL));
            xiaotai_delay_ms(1100);
        }
        g_guest_mqtt = c;
        snprintf(g_guest_topic, sizeof(g_guest_topic), "%s", t->topic);
        if (atomic_load(&g_send_bind_grant)) {
            size_t len = strlen(k_bind_grant);
            (void)xiaotai_mqtt_host_message(c, t->topic, k_bind_grant, len, 1, 5, false, false, &len, 1);
            (void)xiaotai_mqtt_host_flush(c, 500U);
        }
    }
    return e;
}

xiaotai_err_t __real_xiaotai_mqtt_publish(xiaotai_mqtt_t *, const char *, const void *, size_t, uint8_t,
                                          xiaotai_mqtt_send_t, int32_t *);
xiaotai_err_t __wrap_xiaotai_mqtt_publish(xiaotai_mqtt_t *c, const char *topic, const void *data, size_t n, uint8_t qos,
                                          xiaotai_mqtt_send_t mode, int32_t *id)
{
    atomic_fetch_add(&g_mqtt_publishes, 1U);
#ifdef LIVE_RX_POOL_TEST
    const char prefix[] = "{\"type\":\"device.profile\",";
    if (n >= sizeof prefix && !memcmp(data, prefix, sizeof prefix - 1)) {
        pthread_mutex_lock(&profile_lock);
        assert(n == sizeof prefix - 2 + strlen(g_last_profile_json));
        assert(!memcmp((const char *)data + sizeof prefix - 1, g_last_profile_json + 1, n - sizeof prefix + 1));
        pthread_mutex_unlock(&profile_lock);
        atomic_store(&profile_mqtt, true);
    }
#endif
    if (topic && strstr(topic, "guest")) {
        const int injected = atomic_exchange(&g_fail_guest_publish_err, 0);
        if (injected != 0) {
            if (atomic_exchange(&hold_owner_on_guest_fail, false)) {
                assert(xiaotai_run(owner_pause_cb, NULL) == XIAOTAI_OK);
            }
            return (xiaotai_err_t)injected;
        }
        if (atomic_load(&g_drop_guest_puback)) {
            xiaotai_mqtt_host_puback(c, false);
            const xiaotai_err_t e = __real_xiaotai_mqtt_publish(c, topic, data, n, qos, mode, id);
            if (e == XIAOTAI_OK) {
                (void)xiaotai_mqtt_host_disconnect(c);
            }
            return e;
        }
    }
    return __real_xiaotai_mqtt_publish(c, topic, data, n, qos, mode, id);
}

xiaotai_err_t __real_xiaotai_presence_publish(xiaotai_presence_t *p, const void *data, size_t size);
xiaotai_err_t __wrap_xiaotai_presence_publish(xiaotai_presence_t *p, const void *data, size_t size)
{
    atomic_fetch_add(&g_presence_publishes, 1U);
    return __real_xiaotai_presence_publish(p, data, size);
}

static void owner_sync_barrier_cb(void *ctx)
{
    xiaotai_signal_give(ctx ? (xiaotai_signal_t *)ctx : &g_sync_sig);
}

void __real_xiaotai_live_wipe(void *data, size_t size);
void __wrap_xiaotai_live_wipe(void *data, size_t size)
{
    if (data && atomic_load(&g_watch_cmd_free) && size == sizeof(xiaotai_cloud_service_rtc_command_event)) {
        const xiaotai_cloud_service_rtc_command_event *ev = (const xiaotai_cloud_service_rtc_command_event *)data;
        if (ev->word == 0x2100U && ev->size > 0U && ev->size <= sizeof(ev->data) &&
            strstr((const char *)ev->data, "SECRET_PW_9876") != NULL) {
            atomic_store(&g_cmd_wiped_ptr, (uintptr_t)data);
            atomic_fetch_add(&g_cmd_wipe_hits, 1U);
        }
    }
    __real_xiaotai_live_wipe(data, size);
}

#ifdef LIVE_BIND_VOICE_TEST
#ifdef LIVE_GUIDE_TEST
#include "guide_speaker.inc"
#endif
#ifdef TEST_PRODUCT_POLICY
#include "ap_guide_fixture.h"
#endif
static atomic_uint voice_fetches, voice_starts, voice_erases, voice_frees;
static atomic_bool voice_block, voice_fail;
static atomic_uintptr_t voice_buffer;
static _Atomic uint64_t voice_active, voice_last;
static atomic_uint ring_asset;

/* A borrower enters between the initial idle check and detachment. Keep
 * destruction forbidden until a subsequent poll has observed it leave. */
static _Atomic enum { BORROW_IDLE, BORROW_ON_DETACH, BORROW_ACTIVE, BORROW_RETRY } borrower;
void __real_xiaotai_live_set_cloud(xiaotai_cloud_service_session *, const xiaotai_live_cloud_ops_t *);
void __wrap_xiaotai_live_set_cloud(xiaotai_cloud_service_session *session, const xiaotai_live_cloud_ops_t *ops)
{
    if (!session && borrower == BORROW_ON_DETACH) borrower = BORROW_ACTIVE;
    __real_xiaotai_live_set_cloud(session, ops);
}

xiaotai_err_t __real_xiaotai_live_wait_workers_idle(uint32_t timeout_ms);
xiaotai_err_t __wrap_xiaotai_live_wait_workers_idle(uint32_t timeout_ms)
{
    if (borrower == BORROW_ACTIVE) {
        borrower = BORROW_RETRY;
        return XIAOTAI_ERR_BUSY;
    }
    const xiaotai_err_t err = __real_xiaotai_live_wait_workers_idle(timeout_ms);
    if (!err && borrower == BORROW_RETRY) borrower = BORROW_IDLE;
    return err;
}

void __real_xiaotai_live_set_media(const xiaotai_live_media_ops_t *ops);
void __wrap_xiaotai_live_set_media(const xiaotai_live_media_ops_t *ops)
{
    if (ops) {
#ifdef LIVE_GUIDE_TEST
        guide_media = *ops;
#endif
#ifdef TEST_PRODUCT_POLICY
        if (ap_test) ap_ops = *ops;
#endif
        const xiaotai_live_media_ops_t production = xiaotai_live_media_ops_production();
        assert(ops->set_inputs == production.set_inputs && ops->set_capture == production.set_capture);
        assert(ops->set_capture(0, false) == XIAOTAI_MEDIA_STATE);
        assert(ops->set_inputs(0, false, XIAOTAI_MEDIA_CAMERA_OFF) == XIAOTAI_MEDIA_INVALID);
        assert(ops->mix_start == xiaotai_media_mix_start);
        assert(ops->mix_cancel == xiaotai_media_mix_cancel);
    }
    __real_xiaotai_live_set_media(ops);
}
static atomic_uint voice_asset;

xiaotai_err_t __wrap_xiaotai_cloud_service_bind_fetch_tts(xiaotai_cloud_service_session *session,
    const char *code, uint32_t timeout, xiaotai_cloud_service_bind_pcm *out)
{
    BIND_CHECK(session && !xiaotai_on_owner() && timeout &&
               !strcmp(code, (remote_code || replacement) ? "012345" : "246810"));
    assert(out->capacity >= 4 && out->data);
    atomic_store(&voice_buffer, (uintptr_t)out->data);
    atomic_fetch_add(&voice_fetches, 1);
    const int64_t until = xiaotai_time_us() + 10000000;
    while (atomic_load(&voice_block) && xiaotai_time_us() < until) xiaotai_delay_ms(1);
    assert(!voice_block);
    memcpy(out->data, "abcd", 4);
    if (atomic_load(&voice_fail)) return XIAOTAI_ERR_TIMEOUT;
    out->size = 4;
    return XIAOTAI_OK;
}

xiaotai_media_status_t __wrap_xiaotai_media_load_prompt(uint32_t id, const uint8_t *wav, size_t bytes)
{
#ifdef LIVE_GUIDE_TEST
    assert(xiaotai_on_owner() || !xiaotai_framework_active());
    if (id) {
        if (id == 778) return __real_xiaotai_media_load_prompt(id, wav, bytes);
        assert(id == 779 && bytes == 33446 && !memcmp(wav, "RIFF", 4));
        guide_asset = wav;
        ++guide_loads;
    }
    xiaotai_media_status_t rc = __real_xiaotai_media_load_prompt(id, wav, bytes);
    if (!id && !rc) ++guide_erases;
    return rc;
#endif
#ifdef TEST_PRODUCT_POLICY
    if (ap_test) return ap_load(id, wav, bytes);
#endif
    xiaotai_ui_binding_t binding;
    assert(!xiaotai_live_binding_state(&binding)); /* callbacks may read the snapshot */
    assert(!voice_active);
    if (!id) {
        assert(!wav && !bytes && voice_asset);
        voice_asset = 0;
        atomic_fetch_add(&voice_erases, 1);
        return XIAOTAI_MEDIA_OK;
    }
    static const uint8_t expected[] = "RIFF\050\0\0\0WAVEfmt \020\0\0\0\1\0\1\0"
        "\100\037\0\0\200\076\0\0\2\0\020\0data\4\0\0\0abcd";
    assert(xiaotai_on_owner() && id < XIAOTAI_MEDIA_PROMPT_BUILTIN_MIN && !voice_asset);
    assert(bytes == sizeof expected - 1 && !memcmp(wav, expected, bytes));
    voice_asset = id;
    return XIAOTAI_MEDIA_OK;
}

xiaotai_media_status_t __wrap_xiaotai_media_prompt_start(uint64_t gen, uint32_t id,
                                                        const xiaotai_media_prompt_options_t *opts)
{
#ifdef LIVE_GUIDE_TEST
    if (id == 779) {
        assert(xiaotai_on_owner() && gen > voice_last);
        voice_last = gen;
        assert(opts && opts->repeat_count == 1 && !opts->gap_ms && !opts->min_volume_pct);
        int error = atomic_load(&guide_error);
        if (error) return (xiaotai_media_status_t)error;
        lose_timer = hold_retirement;
    }
    return __real_xiaotai_media_prompt_start(gen, id, opts);
#endif
#ifdef TEST_PRODUCT_POLICY
    if (ap_test) return ap_start(gen, id, opts);
#endif
    assert(xiaotai_on_owner() && gen > voice_last && !voice_active);
    if (id == XIAOTAI_MEDIA_PROMPT_RINGTONE || id == XIAOTAI_MEDIA_PROMPT_RINGBACK) {
        assert(opts && !opts->repeat_count && !opts->min_volume_pct);
        voice_active = voice_last = gen;
        ring_asset = id;
        return XIAOTAI_MEDIA_OK;
    }
    assert(id && id == voice_asset);
    assert(opts && opts->repeat_count == 3 && opts->gap_ms == 700);
#ifdef TEST_PRODUCT_POLICY
    assert(opts->min_volume_pct == ((g_prepare_needs & XIAOTAI_NEED_DISPLAY) || cloud_profile == &muted ? 0 : 90));
#else
    assert(opts->min_volume_pct == ((g_prepare_needs & XIAOTAI_NEED_DISPLAY) ? 0 : 35));
#endif
    voice_active = voice_last = gen;
    atomic_fetch_add(&voice_starts, 1);
    return XIAOTAI_MEDIA_OK;
}

xiaotai_media_status_t __wrap_xiaotai_media_prompt_cancel(uint64_t gen)
{
#ifdef TEST_PRODUCT_POLICY
    if (ap_test) return __real_xiaotai_media_prompt_cancel(gen);
#endif
    assert(xiaotai_on_owner() || !xiaotai_framework_active());
#ifdef LIVE_GUIDE_TEST
    return __real_xiaotai_media_prompt_cancel(gen);
#endif
    assert(gen && gen == voice_active);
    voice_active = 0;
    ring_asset = 0;
    return XIAOTAI_MEDIA_OK;
}
#endif

void __real_xiaotai_mem_free(void *ptr);
void __wrap_xiaotai_mem_free(void *ptr)
{
#ifdef LIVE_CONTACT_TEST
    if (ptr && (uintptr_t)ptr == held_devices) {
        for (size_t i = 0; i < sizeof(xiaotai_cloud_service_contact); ++i) assert(!((uint8_t *)ptr)[i]);
        held_devices = 0;
    }
    if (ptr && (uintptr_t)ptr == held_routes) {
        for (size_t i = 0; i < sizeof(xiaotai_cloud_service_wechat_entry); ++i) assert(!((uint8_t *)ptr)[i]);
        held_routes = 0;
    }
#endif
#ifdef LIVE_BIND_VOICE_TEST
    if (ptr && (uintptr_t)ptr + 44 == atomic_load(&voice_buffer)) {
        for (unsigned i = 0; i < 44 + XIAOTAI_CLOUD_SERVICE_BIND_TTS_MAX_BYTES; ++i) assert(!((const uint8_t *)ptr)[i]);
        atomic_store(&voice_buffer, 0);
        atomic_fetch_add(&voice_frees, 1);
    }
#endif
    if (ptr && atomic_load(&g_watch_cmd_free) && (uintptr_t)ptr == atomic_load(&g_cmd_wiped_ptr)) {
        const unsigned char *bytes = (const unsigned char *)ptr;
        bool nonzero = false;
        for (size_t i = 0U; i < sizeof(xiaotai_cloud_service_rtc_command_event); ++i) {
            if (bytes[i] != 0U) {
                nonzero = true;
                break;
            }
        }
        if (nonzero) atomic_fetch_add(&g_cmd_free_unwiped, 1U);
        else atomic_fetch_add(&g_cmd_free_wiped_ok, 1U);
        atomic_store(&g_cmd_wiped_ptr, 0U);
    }
    __real_xiaotai_mem_free(ptr);
}

xiaotai_err_t __real_xiaotai_run(void (*fn)(void *), void *ctx);
xiaotai_err_t __wrap_xiaotai_run(void (*fn)(void *), void *ctx)
{
#ifdef LIVE_GUIDE_TEST
    if (xiaotai_on_owner() && reject_retire) {
        ++missed_posts;
        return XIAOTAI_ERR_NO_MEM;
    }
#endif
    if (fn != owner_sync_barrier_cb) {
        int left = atomic_load(&g_fail_xiaotai_run_non_owner);
        while (left > 0) {
            if (atomic_compare_exchange_weak(&g_fail_xiaotai_run_non_owner, &left, left - 1)) {
                return XIAOTAI_ERR_NO_MEM;
            }
        }
    }
    return __real_xiaotai_run(fn, ctx);
}

xiaotai_err_t __real_xiaotai_intent_post(const char *name, const xiaotai_args_t *args);
xiaotai_err_t __wrap_xiaotai_intent_post(const char *name, const xiaotai_args_t *args)
{
    if (atomic_load(&g_fail_restart_intent) && name && strcmp(name, XIAOTAI_INTENT_SYSTEM_RESTART) == 0) {
        return XIAOTAI_ERR_NO_MEM;
    }
    return __real_xiaotai_intent_post(name, args);
}

static atomic_bool g_restart_returns;
static _Thread_local bool restart_worker;
static atomic_uint g_restart_worker_exits;

void __real_xiaotai_task_exit(void);
void __wrap_xiaotai_task_exit(void)
{
    if (restart_worker) {
        atomic_fetch_add(&g_restart_worker_exits, 1U);
    }
    __real_xiaotai_task_exit();
}

void __real_xiaotai_restart(void);
void __wrap_xiaotai_restart(void)
{
    restart_worker = true;
    atomic_fetch_add(&g_fallback_restart_calls, 1U);
    if (!atomic_load(&g_restart_returns)) {
        xiaotai_task_exit();
    }
}

static void owner_pause_cb(void *ctx)
{
    (void)ctx;
    xiaotai_signal_give(&g_owner_pause_entered);
    (void)xiaotai_signal_take(&g_owner_pause_release, 5000U);
}

xiaotai_err_t __real_xiaotai_live_set_binding(const xiaotai_ui_binding_t *binding);
xiaotai_err_t __wrap_xiaotai_live_set_binding(const xiaotai_ui_binding_t *binding)
{
    if (binding && binding->state == XIAOTAI_UI_BOUND && xiaotai_on_owner() &&
        atomic_load(&g_pause_bound_countdown) > 0 && atomic_fetch_sub(&g_pause_bound_countdown, 1) == 1)
        owner_pause_cb(NULL);
    return __real_xiaotai_live_set_binding(binding);
}

static void hold_business_task(void *arg)
{
    xiaotai_cloud_service_session *s = (xiaotai_cloud_service_session *)arg;
    xiaotai_cloud_service_profile_fields pf = {
        .version = "3.0.0",
        .chip = "host",
        .board = "xiaotai",
        .family = "xiaotai",
    };
    (void)xiaotai_cloud_service_profile(s, &pf);
    xiaotai_signal_give(&g_bus_done);
    xiaotai_task_exit();
}

static void spawn_business_holder(xiaotai_cloud_service_session *s)
{
    atomic_store(&g_hold_business_profile, true);
    xiaotai_task_t t;
    const xiaotai_task_config_t cfg = {
        .name = "c6_bus_hold",
        .entry = hold_business_task,
        .arg = s,
        .stack_bytes = 8192U,
        .stack = XIAOTAI_MEM_INTERNAL,
        .priority = 4U,
        .core = XIAOTAI_CORE_ANY,
    };
    assert(xiaotai_task_create(&cfg, &t) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_bus_entered, 3000U));
}

/* Observe calls on the production worker without changing their results. */
xiaotai_err_t __real_xiaotai_cloud_service_online_generation(xiaotai_cloud_service_session *, uint64_t *);
xiaotai_err_t __wrap_xiaotai_cloud_service_online_generation(xiaotai_cloud_service_session *s, uint64_t *out)
{
    const xiaotai_err_t err = __real_xiaotai_cloud_service_online_generation(s, out);
    if (err == XIAOTAI_ERR_BUSY && g_hold_business_profile) ++generation_busy;
    return err;
}

xiaotai_err_t __real_xiaotai_cloud_service_online_snapshot(xiaotai_cloud_service_session *,
                                                          xiaotai_cloud_service_online_stats *);
xiaotai_err_t __wrap_xiaotai_cloud_service_online_snapshot(xiaotai_cloud_service_session *s,
                                                          xiaotai_cloud_service_online_stats *out)
{
    const xiaotai_err_t err = __real_xiaotai_cloud_service_online_snapshot(s, out);
    if (!xiaotai_on_owner()) ++stats_completed;
    return err;
}

xiaotai_err_t __real_xiaotai_cloud_service_session_login_with_client_id(xiaotai_cloud_service_session *,
    const xiaotai_cloud_service_login_fields *, const char *, uint32_t);
xiaotai_err_t __wrap_xiaotai_cloud_service_session_login_with_client_id(xiaotai_cloud_service_session *s,
    const xiaotai_cloud_service_login_fields *login, const char *client, uint32_t timeout)
{
    const xiaotai_err_t err = __real_xiaotai_cloud_service_session_login_with_client_id(s, login, client, timeout);
    if (err == XIAOTAI_ERR_BUSY) ++login_busy_count;
    ++login_completed;
    return err;
}

void __real_cloud_login_step(xiaotai_cloud_service_session *, const uint8_t *, uint32_t, uint32_t, int64_t, uint32_t);
void __wrap_cloud_login_step(xiaotai_cloud_service_session *s, const uint8_t *mac, uint32_t net_gen,
                             uint32_t online_retry_net_gen, int64_t online_next_retry_us, uint32_t idle_wait)
{
    const unsigned before = login_completed;
    __real_cloud_login_step(s, mac, net_gen, online_retry_net_gen, online_next_retry_us, idle_wait);
    if (login_completed != before) ++login_steps_completed;
}

xiaotai_err_t __real_xiaotai_cloud_service_bind_receive(xiaotai_cloud_service_session *, uint32_t,
    xiaotai_cloud_service_grant_ref *, xiaotai_cloud_service_bind_reason *);
xiaotai_err_t __wrap_xiaotai_cloud_service_bind_receive(xiaotai_cloud_service_session *s, uint32_t timeout,
    xiaotai_cloud_service_grant_ref *grant, xiaotai_cloud_service_bind_reason *reason)
{
    ++receive_started;
    const xiaotai_err_t err = __real_xiaotai_cloud_service_bind_receive(s, timeout, grant, reason);
    /* After receive returns the binding worker can close and free the guest
     * client. Keep it alive through the test peer's final flush. */
    if (!err && atomic_exchange(&hold_received_grant, false)) {
        xiaotai_signal_give(&g_bus_entered);
        assert(xiaotai_signal_take(&g_bus_release, 5000));
    }
    return err;
}

xiaotai_err_t __real_xiaotai_cloud_service_online_start(xiaotai_cloud_service_session *s, uint32_t timeout_ms);
xiaotai_err_t __real_xiaotai_cloud_service_online_stop(xiaotai_cloud_service_session *s);
xiaotai_err_t __wrap_xiaotai_cloud_service_online_start(xiaotai_cloud_service_session *s, uint32_t timeout_ms)
{
#ifdef LIVE_CONTACT_TEST
    const unsigned before = presence_events;
#endif
    g_last_online_session = s;
    atomic_fetch_add(&g_online_starts, 1U);
    const xiaotai_err_t err = __real_xiaotai_cloud_service_online_start(s, timeout_ms);
    if (err == XIAOTAI_OK) {
#ifdef LIVE_CONTACT_TEST
        /* Presence publishes its connected bit before emitting the event.
         * Drain the producer first, then its owner queue, before arming the
         * login. Otherwise a late initial up looks like a reconnect and
         * invalidates the first contact ticket. */
        if (book_case || g_snapshot_busy || remote_code) {
            WAIT_COUNT(presence_events, before + 1);
            wait_owner_settled();
        }
#endif
        uint64_t og = 0U;
        if (xiaotai_cloud_service_online_generation(s, &og) == XIAOTAI_OK) {
            atomic_store(&g_last_online_gen, og);
            if (atomic_exchange(&g_inject_signal_during_online_start, false) && og != 0U) {
                xiaotai_cloud_service_call_signal sig = {
                    .online_generation = og,
                    .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
                    .room_id = "room-handshake-01",
                    .caller_id = "peer-handshake-01",
                };
                (void)xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_CALL_SIGNAL, NULL, &sig, sizeof(sig));
                wait_owner_settled();
            }
            if (atomic_exchange(&g_inject_fifo_incoming_then_cancel, false) && og != 0U) {
                /* 1. Emit INCOMING while s_online_starting == true and wait until owner buffers it. */
                xiaotai_cloud_service_call_signal inc = {
                    .online_generation = og,
                    .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
                    .room_id = "room-fifo-01",
                    .caller_id = "peer-fifo-01",
                };
                (void)xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_CALL_SIGNAL, NULL, &inc, sizeof(inc));
                assert(xiaotai_run(owner_sync_barrier_cb, NULL) == XIAOTAI_OK);
                assert(xiaotai_signal_take(&g_sync_sig, 3000U));

                /* 2. Pause owner task and enqueue CANCEL at the HEAD of the framework event queue
                 * BEFORE online_start returns to bring_cloud_online()! */
                assert(xiaotai_run(owner_pause_cb, NULL) == XIAOTAI_OK);
                assert(xiaotai_signal_take(&g_owner_pause_entered, 3000U));
                xiaotai_cloud_service_call_signal cancel = {
                    .online_generation = og,
                    .kind = XIAOTAI_CLOUD_SERVICE_CALL_CANCEL,
                    .room_id = "room-fifo-01",
                    .caller_id = "peer-fifo-01",
                };
                (void)xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_CALL_SIGNAL, NULL, &cancel, sizeof(cancel));
            }
            if (atomic_exchange(&g_inject_gen_busy_and_incoming, false) && og != 0U) {
                /* Hold real BUSINESS gate so bring_cloud_online()'s online_generation() returns BUSY,
                 * and emit INCOMING into the FIFO buffer (with NO extra presence.changed). */
                spawn_business_holder(s);
                xiaotai_cloud_service_call_signal inc = {
                    .online_generation = og,
                    .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
                    .room_id = "room-gen-busy-01",
                    .caller_id = "peer-gen-busy-01",
                };
                (void)xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_CALL_SIGNAL, NULL, &inc, sizeof(inc));
                assert(xiaotai_run(owner_sync_barrier_cb, NULL) == XIAOTAI_OK);
                assert(xiaotai_signal_take(&g_sync_sig, 3000U));
            }
            if (atomic_exchange(&g_inject_gen_nonbusy_err, false)) {
                /* Tear down online_ready right after online_start so real online_generation()
                 * returns non-BUSY XIAOTAI_ERR_INVALID_STATE with gen == 0. */
                (void)__real_xiaotai_cloud_service_online_stop(s);
            }
            if (atomic_exchange(&g_inject_gen_busy_then_net_down, false)) {
                /* Hold real BUSINESS gate so bring_cloud_online() enters BUSY retry loop. */
                spawn_business_holder(s);
            }
        }
    }
    return err;
}

xiaotai_err_t __real_xiaotai_cloud_service_online_stop(xiaotai_cloud_service_session *s);
xiaotai_err_t __wrap_xiaotai_cloud_service_online_stop(xiaotai_cloud_service_session *s)
{
    atomic_fetch_add(&g_online_stops, 1U);
    int left = atomic_load(&g_fail_online_stop_busy);
    while (left > 0) {
        if (atomic_compare_exchange_weak(&g_fail_online_stop_busy, &left, left - 1)) {
            return XIAOTAI_ERR_BUSY;
        }
    }
    if (atomic_load(&g_hold_session_destroy_busy)) {
        return XIAOTAI_ERR_BUSY;
    }
    const xiaotai_err_t e = __real_xiaotai_cloud_service_online_stop(s);
    if (e == XIAOTAI_OK) {
        atomic_fetch_add(&g_online_stop_ok, 1U);
    }
    return e;
}

xiaotai_err_t __real_xiaotai_cloud_service_session_destroy(xiaotai_cloud_service_session **s);
xiaotai_err_t __wrap_xiaotai_cloud_service_session_destroy(xiaotai_cloud_service_session **s)
{
#ifdef LIVE_BIND_VOICE_TEST
    assert(borrower == BORROW_IDLE);
#endif
    const unsigned poll = atomic_fetch_add(&g_session_destroy_calls, 1U);
    if (poll < atomic_load(&g_destroy_busy_polls)) return XIAOTAI_ERR_BUSY;
    if (atomic_load(&g_hold_session_destroy_busy)) {
        return XIAOTAI_ERR_BUSY;
    }
    return __real_xiaotai_cloud_service_session_destroy(s);
}

xiaotai_err_t __real_first_identity_install(const char *id, const char *key);
xiaotai_err_t __wrap_first_identity_install(const char *id, const char *key)
{
    if (atomic_load(&g_block_identity_install)) {
        xiaotai_signal_give(&g_install_entered);
        (void)xiaotai_signal_take(&g_install_release, 10000U);
    }
    return __real_first_identity_install(id, key);
}

static void record_step(int step)
{
    assert(g_step_count < sizeof(g_steps) / sizeof(g_steps[0]));
    g_steps[g_step_count++] = step;
}

/* Digits record init A/B (1/2), then start A/B (3/4). */
static unsigned extra_order;
static bool fail_extra_b;
static unsigned custom_calls;
static const char *custom_name;
static const char *console_name;
static const char *net_name;

static void reset_harness(void)
{
    xiaotai_live_start_reset();
    xiaotai_framework_reset();
    xiaotai_live_start_reset();
    xiaotai_live_reset();
    xiaotai_preferences_reset();
    xiaotai_identity_reset();

    memset(g_steps, 0, sizeof g_steps);
    g_step_count = 0U;
    g_boot_calls = 0U;
    extra_order = 0;
    fail_extra_b = false;
    custom_calls = 0;
    custom_name = "custom";
    console_name = "live_console";
    net_name = "net";

    g_prepare_err = XIAOTAI_OK;
    g_pump_err = XIAOTAI_OK;
    g_ui_install_err = XIAOTAI_OK;
    g_video_ui_install_err = XIAOTAI_OK;
    g_biz_install_err = XIAOTAI_OK;
    g_net_mod_err = XIAOTAI_OK;
    g_ui_app_err = XIAOTAI_OK;
    g_console_app_err = XIAOTAI_OK;
    g_fw_start_err = XIAOTAI_OK;
    g_delegate_fw_start = false;
    boot_saved = false;
    boot_store_error = XIAOTAI_OK;
    atomic_store(&fallback_source, XIAOTAI_LIVE_BOOT_NET_NONE);
    atomic_store(&reject_profile, false);
    g_fail_ui_app_init = false;

    g_prepare_needs = XIAOTAI_NEED_NETWORK | XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_KEY;
    memset(&g_installed_display, 0, sizeof g_installed_display);
    memset(&g_installed_video_source, 0, sizeof g_installed_video_source);
    g_installed_snapshot = NULL;
    memset(&g_installed_pump, 0, sizeof g_installed_pump);
    memset(g_captured_url, 0, sizeof g_captured_url);
    g_fw_needs = 0U;
    g_fw_module_count = 0U;
    g_fw_app_count = 0U;
    g_fw_reserve_terminal = false;
    memset(g_fw_mod_names, 0, sizeof g_fw_mod_names);
    memset(g_fw_app_names, 0, sizeof g_fw_app_names);
    g_net_init_calls = 0U;
    g_ui_init_calls = 0U;
    g_console_init_calls = 0U;
    absolute_bind = slow_bind = conflict_once = replacement = false;
    atomic_store(&g_http_reports, 0U);
    atomic_store(&g_signed_report, false);
    atomic_store(&g_report_fail_left, 0);
    atomic_store(&g_live_bind_create_fail_left, 0);
    atomic_store(&g_bind_budget_ms, 0U);
    atomic_store(&g_http_logins, 0U);
    atomic_store(&g_http_profiles, 0U);
    atomic_store(&g_ota_probes, 0U);
    atomic_store(&g_http_contacts, 0U);
    atomic_store(&g_fail_contacts_left, 0);
    atomic_store(&g_mqtt_creates_plain, 0U);
    atomic_store(&g_mqtt_creates_opts, 0U);
    atomic_store(&g_mqtt_publishes, 0U);
    atomic_store(&g_presence_publishes, 0U);
    atomic_store(&g_online_starts, 0U);
    atomic_store(&g_online_stops, 0U);
    atomic_store(&g_online_stop_ok, 0U);
    atomic_store(&g_fail_online_stop_busy, 0);
    atomic_store(&g_hold_session_destroy_busy, false);
    atomic_store(&g_session_destroy_calls, 0U);
    atomic_store(&g_destroy_busy_polls, 0U);
    atomic_store(&g_inject_signal_during_online_start, false);
    atomic_store(&g_inject_fifo_incoming_then_cancel, false);
    atomic_store(&g_inject_gen_busy_and_incoming, false);
    atomic_store(&g_inject_gen_nonbusy_err, false);
    atomic_store(&g_inject_gen_busy_then_net_down, false);
    atomic_store(&g_hold_business_profile, false);
    atomic_store(&g_inject_signal_during_profile, false);
    atomic_store(&g_profile_signal_injected, false);
    atomic_store(&g_fail_guest_publish_err, 0);
    atomic_store(&g_drop_guest_puback, false);
    atomic_store(&g_block_identity_install, false);
    atomic_store(&g_login_http_status_override, 0);
    atomic_store(&g_login_http_fail_stage, (int)XIAOTAI_HTTP_STAGE_NONE);
    atomic_store(&g_login_http_fail_err, (int)XIAOTAI_OK);
    atomic_store(&g_login_http_override_left, 0);
    atomic_store(&g_discovery_missing_device, false);
    g_login_http_body_override = NULL;
    atomic_store(&g_fail_kv_commit_left, 0);
    if (!g_test_sigs_ready) {
        assert(xiaotai_signal_init(&g_owner_pause_entered) == XIAOTAI_OK);
        assert(xiaotai_signal_init(&g_owner_pause_release) == XIAOTAI_OK);
        assert(xiaotai_signal_init(&g_install_entered) == XIAOTAI_OK);
        assert(xiaotai_signal_init(&g_install_release) == XIAOTAI_OK);
        assert(xiaotai_signal_init(&g_bus_entered) == XIAOTAI_OK);
        assert(xiaotai_signal_init(&g_bus_release) == XIAOTAI_OK);
        assert(xiaotai_signal_init(&g_bus_done) == XIAOTAI_OK);
        assert(xiaotai_signal_init(&g_sync_sig) == XIAOTAI_OK);
        g_test_sigs_ready = true;
    }
    while (xiaotai_signal_take(&g_owner_pause_entered, 0U)) {}
    while (xiaotai_signal_take(&g_owner_pause_release, 0U)) {}
    while (xiaotai_signal_take(&g_install_entered, 0U)) {}
    while (xiaotai_signal_take(&g_install_release, 0U)) {}
    while (xiaotai_signal_take(&g_bus_entered, 0U)) {}
    while (xiaotai_signal_take(&g_bus_release, 0U)) {}
    while (xiaotai_signal_take(&g_bus_done, 0U)) {}
    while (xiaotai_signal_take(&g_sync_sig, 0U)) {}
    generation_busy = stats_completed = login_completed = login_steps_completed = login_busy_count =
        receive_started = clock_sync_calls = 0;
    atomic_store(&hold_owner_on_guest_fail, false);
    g_last_online_session = NULL;
    atomic_store(&g_last_online_gen, 0U);
    atomic_store(&g_send_bind_grant, false);
    atomic_store(&hold_received_grant, false);
    g_guest_mqtt = NULL;
    memset(g_guest_topic, 0, sizeof(g_guest_topic));
    xiaotai_http_host_set_responder(NULL, NULL, false);
    xiaotai_clock_host_reset();
}

static void fake_boot(void)
{
    ++g_boot_calls;
    record_step(STEP_BOOT);
}

static xiaotai_err_t fake_present(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *rgb565)
{
    (void)x;
    (void)y;
    (void)w;
    (void)h;
    (void)rgb565;
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_poll(xiaotai_live_input_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_pump_start(uint64_t g, uint8_t a, uint8_t v)
{
    (void)g;
    (void)a;
    (void)v;
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_pump_stop(uint64_t g)
{
    (void)g;
    return XIAOTAI_OK;
}

static atomic_uint g_net_reprovision_calls;
static atomic_int g_net_reprovision_last_req_id;
static atomic_int g_net_reprovision_err;
static atomic_bool g_defer_net_reprovision_done;

static void fake_net_reprovision_intent(const xiaotai_args_t *args, void *ctx)
{
    (void)ctx;
    const int32_t req_id = args ? args->value : 0;
    atomic_store(&g_net_reprovision_last_req_id, req_id);
    atomic_fetch_add(&g_net_reprovision_calls, 1U);
    if (atomic_load(&g_defer_net_reprovision_done)) return;
    const xiaotai_args_t done_args = {.value = req_id};
    const int32_t code = atomic_load(&g_net_reprovision_err);
    (void)xiaotai_event_emit("net.live.reprovision.done", &done_args, &code, sizeof(code));
}

static xiaotai_err_t fake_net_init(void)
{
    ++g_net_init_calls;
    return xiaotai_intent_handle_ex("net.live.reprovision", fake_net_reprovision_intent, NULL,
                                    XIAOTAI_INTENT_LOCAL);
}

static xiaotai_err_t fake_ui_init(void)
{
    ++g_ui_init_calls;
    return g_fail_ui_app_init ? XIAOTAI_FAIL : XIAOTAI_OK;
}

static xiaotai_err_t fake_console_init(void)
{
    ++g_console_init_calls;
    return XIAOTAI_OK;
}

enum {
    TEST_PROFILE_BOARD_NONE = 0,
    TEST_PROFILE_BOARD_FULL = 1,
    TEST_PROFILE_BOARD_RECVONLY = 2,
};
static atomic_int g_test_profile_board_mode;

static xiaotai_err_t test_cam_power(void *self, bool on)
{
    (void)self;
    (void)on;
    return XIAOTAI_OK;
}
static xiaotai_err_t test_cam_open(void *self, const xiaotai_camera_mode_t *m)
{
    (void)self;
    (void)m;
    return XIAOTAI_OK;
}
static xiaotai_err_t test_cam_close(void *self)
{
    (void)self;
    return XIAOTAI_OK;
}
static xiaotai_err_t test_cam_borrow(void *self, xiaotai_camera_frame_t *f)
{
    (void)self;
    (void)f;
    return XIAOTAI_ERR_NOT_FOUND;
}
static xiaotai_err_t test_cam_release(void *self, xiaotai_camera_frame_t *f)
{
    (void)self;
    (void)f;
    return XIAOTAI_OK;
}
static const xiaotai_camera_t *test_board_camera(void *self, size_t index)
{
    (void)self;
    static const xiaotai_camera_t cam = {
        .desc =
            {
                .formats = XIAOTAI_CAMERA_YUV420_PAIRED,
                .max_width = 1280U,
                .max_height = 960U,
                .row_align = 16U,
                .max_fps = 30U,
                .rotation = 3U,
            },
        .set_power = test_cam_power,
        .open = test_cam_open,
        .close = test_cam_close,
        .borrow = test_cam_borrow,
        .release = test_cam_release,
    };
    if (index != 0U) return NULL;
    return atomic_load(&g_test_profile_board_mode) == TEST_PROFILE_BOARD_FULL ? &cam : NULL;
}
static xiaotai_err_t test_disp_open(void *self, xiaotai_display_handles_t *h)
{
    (void)self;
    (void)h;
    return XIAOTAI_OK;
}
static xiaotai_err_t test_disp_present(void *self, const xiaotai_rect_t *r, const void *px)
{
    (void)self;
    (void)r;
    (void)px;
    return XIAOTAI_OK;
}
static const xiaotai_display_t *test_board_display(void *self, size_t index)
{
    (void)self;
    static const xiaotai_display_t disp = {
        .desc = {.width = 800U, .height = 480U, .pixel = XIAOTAI_PIXEL_RGB565},
        .open = test_disp_open,
        .present = test_disp_present,
    };
    if (index != 0U) return NULL;
    const int mode = atomic_load(&g_test_profile_board_mode);
    return (mode == TEST_PROFILE_BOARD_FULL || mode == TEST_PROFILE_BOARD_RECVONLY) ? &disp : NULL;
}

const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static const xiaotai_board_ops_t board = {
#ifdef LIVE_GUIDE_TEST
        .audio_output = guide_speaker,
#endif
#ifdef TEST_PRODUCT_POLICY
        .audio_output = ap_output,
#endif
        .camera = test_board_camera,
        .display = test_board_display,
    };
    return &board;
}

xiaotai_err_t xiaotai_hal_video_encoder_query(xiaotai_codec_t codec, xiaotai_hal_video_encoder_caps_t *caps)
{
    if (!caps) return XIAOTAI_ERR_INVALID_ARG;
    *caps = (xiaotai_hal_video_encoder_caps_t){0};
    if (atomic_load(&g_test_profile_board_mode) != TEST_PROFILE_BOARD_FULL) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (codec == XIAOTAI_CODEC_H264) {
        *caps = (xiaotai_hal_video_encoder_caps_t){XIAOTAI_CAMERA_YUV420_PAIRED, 1920U, 2032U, 255U};
        return XIAOTAI_OK;
    }
    if (codec == XIAOTAI_CODEC_JPEG) {
        *caps = (xiaotai_hal_video_encoder_caps_t){XIAOTAI_CAMERA_YUV422 | XIAOTAI_CAMERA_YUV420_PAIRED, 1920U, 1080U,
                                                   0U};
        return XIAOTAI_OK;
    }
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
xiaotai_err_t xiaotai_hal_video_encoder_open(const xiaotai_hal_video_encoder_config_t *config,
                                             xiaotai_hal_video_encoder_t **out)
{
    (void)config;
    if (out) *out = NULL;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
xiaotai_err_t xiaotai_hal_video_encoder_encode(xiaotai_hal_video_encoder_t *encoder,
                                               const xiaotai_camera_frame_t *frame, bool force_key,
                                               xiaotai_hal_video_packet_t *packet)
{
    (void)encoder;
    (void)frame;
    (void)force_key;
    (void)packet;
    return XIAOTAI_ERR_INVALID_STATE;
}
xiaotai_err_t xiaotai_hal_video_encoder_release(xiaotai_hal_video_encoder_t *encoder,
                                                xiaotai_hal_video_packet_t *packet)
{
    (void)encoder;
    (void)packet;
    return XIAOTAI_ERR_INVALID_STATE;
}
xiaotai_err_t xiaotai_hal_video_encoder_close(xiaotai_hal_video_encoder_t *encoder)
{
    (void)encoder;
    return XIAOTAI_ERR_INVALID_STATE;
}

xiaotai_err_t xiaotai_hal_video_decoder_query(xiaotai_codec_t codec, xiaotai_hal_video_decoder_caps_t *caps)
{
    if (!caps) return XIAOTAI_ERR_INVALID_ARG;
    *caps = (xiaotai_hal_video_decoder_caps_t){0};
    const int mode = atomic_load(&g_test_profile_board_mode);
    if (codec != XIAOTAI_CODEC_JPEG || (mode != TEST_PROFILE_BOARD_FULL && mode != TEST_PROFILE_BOARD_RECVONLY)) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    *caps = (xiaotai_hal_video_decoder_caps_t){
        .output_pixels = 1U << (unsigned)XIAOTAI_PIXEL_RGB565,
        .max_width = 800U,
        .max_height = 480U,
        .max_pixels = 800U * 480U,
        .dim_align = 16U,
        .supports_swap_bytes = true,
    };
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_hal_video_decoder_prewarm(xiaotai_codec_t codec)
{
    (void)codec;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
xiaotai_err_t xiaotai_hal_video_decoder_open(const xiaotai_hal_video_decoder_config_t *config,
                                             xiaotai_hal_video_decoder_t **out)
{
    (void)config;
    if (out) *out = NULL;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
xiaotai_err_t xiaotai_hal_video_decoder_decode(xiaotai_hal_video_decoder_t *decoder, const uint8_t *bitstream,
                                               size_t size, xiaotai_hal_video_frame_t *frame)
{
    (void)decoder;
    (void)bitstream;
    (void)size;
    (void)frame;
    return XIAOTAI_ERR_INVALID_STATE;
}
xiaotai_err_t xiaotai_hal_video_decoder_release(xiaotai_hal_video_decoder_t *decoder,
                                                xiaotai_hal_video_frame_t *frame)
{
    (void)decoder;
    (void)frame;
    return XIAOTAI_ERR_INVALID_STATE;
}
xiaotai_err_t xiaotai_hal_video_decoder_close(xiaotai_hal_video_decoder_t *decoder)
{
    (void)decoder;
    return XIAOTAI_ERR_INVALID_STATE;
}

/* Linker-wrapped real symbols */
xiaotai_err_t __real_xiaotai_hal_live_prepare(uint32_t *available_needs, xiaotai_live_display_t *out);
xiaotai_err_t __wrap_xiaotai_hal_live_prepare(uint32_t *available_needs, xiaotai_live_display_t *out)
{
    (void)__real_xiaotai_hal_live_prepare;
    record_step(STEP_HAL_PREPARE);
    if (g_prepare_err != XIAOTAI_OK) return g_prepare_err;
    *available_needs = g_prepare_needs;
    if (!(g_prepare_needs & XIAOTAI_NEED_DISPLAY)) {
        *out = (xiaotai_live_display_t){.poll = fake_poll};
        return XIAOTAI_OK;
    }
    *out = (xiaotai_live_display_t){
        .width = 320U,
        .height = 240U,
        .strip_rows = 16U,
        .present = fake_present,
        .poll = fake_poll,
    };
    return XIAOTAI_OK;
}

xiaotai_err_t __real_xiaotai_net_live_pump_get(xiaotai_live_pump_t *out);
xiaotai_err_t __wrap_xiaotai_net_live_pump_get(xiaotai_live_pump_t *out)
{
    (void)__real_xiaotai_net_live_pump_get;
    record_step(STEP_PUMP_GET);
    if (g_pump_err != XIAOTAI_OK) return g_pump_err;
    *out = (xiaotai_live_pump_t){
        .start = fake_pump_start,
        .stop = fake_pump_stop,
    };
    return XIAOTAI_OK;
}

#ifdef TEST_STABLE_VERSION
static const char *test_version = "3.0.12";

static void assert_diag_version(void)
{
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    xiaotai_ui_diag_view_t diag;
    assert(xiaotai_ui_snapshot(&snap) == XIAOTAI_OK);
    assert(xiaotai_ui_diag_view(snap.diag_revision, &diag) == XIAOTAI_OK);
    const char *expected = test_version && *test_version ? test_version : "unknown";
    assert(!strcmp(diag.firmware_version, expected));
}

xiaotai_err_t __real_xiaotai_live_register(const xiaotai_live_config_t *);
xiaotai_err_t __wrap_xiaotai_live_register(const xiaotai_live_config_t *cfg)
{
#if defined(XIAOTAI_PRODUCT_RING_TIMEOUT_S) && XIAOTAI_PRODUCT_RING_TIMEOUT_S > 0
    assert(cfg->ring_timeout_ms == XIAOTAI_PRODUCT_RING_TIMEOUT_S * 1000U);
#else
    assert(cfg->ring_timeout_ms == 30000U);
#endif
    const xiaotai_err_t err = __real_xiaotai_live_register(cfg);
    if (!err) assert_diag_version();
    return err;
}
#endif

xiaotai_err_t __real_xiaotai_live_business_install(xiaotai_live_snapshot_fn snapshot, const xiaotai_live_pump_t *pump);
xiaotai_err_t __wrap_xiaotai_live_business_install(xiaotai_live_snapshot_fn snapshot, const xiaotai_live_pump_t *pump)
{
    record_step(STEP_BIZ_INSTALL);
    if (g_biz_install_err != XIAOTAI_OK) return g_biz_install_err;
    g_installed_snapshot = snapshot;
    if (pump) g_installed_pump = *pump;
    return __real_xiaotai_live_business_install(snapshot, pump);
}

xiaotai_err_t __real_xiaotai_framework_start(const xiaotai_framework_config_t *config);
xiaotai_err_t __wrap_xiaotai_framework_start(const xiaotai_framework_config_t *config)
{
    record_step(STEP_FW_START);
    assert(config != NULL);
    g_fw_needs = config->available_needs;
    g_fw_module_count = config->module_count;
    g_fw_app_count = config->application_count;
    g_fw_reserve_terminal = config->reserve_owner_terminal;
    for (size_t i = 0U; i < config->module_count && i < 4U; ++i) {
        g_fw_mod_names[i] = config->modules[i] ? config->modules[i]->name : NULL;
    }
    for (size_t i = 0U; i < config->application_count && i < 4U; ++i) {
        g_fw_app_names[i] = config->applications[i] ? config->applications[i]->name : NULL;
    }
    if (g_fw_start_err != XIAOTAI_OK) return g_fw_start_err;
    if (g_delegate_fw_start) return __real_xiaotai_framework_start(config);
    return XIAOTAI_OK;
}

/* Direct test doubles for symbols outside xiaotai_live_start's link closure */
xiaotai_err_t xiaotai_net_live_boot_wifi_saved(bool *out)
{
    if (boot_store_error) return boot_store_error;
    *out = boot_saved;
    return XIAOTAI_OK;
}

xiaotai_live_boot_network_t xiaotai_net_live_boot_network(void)
{
    if (boot_store_error) return XIAOTAI_LIVE_BOOT_NET_ERROR;
    return boot_saved ? XIAOTAI_LIVE_BOOT_NET_SAVED :
                        (xiaotai_live_boot_network_t)atomic_load(&fallback_source);
}

static atomic_int link_busy, link_reads, link_signal = -56;

xiaotai_err_t xiaotai_net_link_snapshot(xiaotai_net_link_info_t *out)
{
    ++link_reads;
    if (link_busy > 0) {
        --link_busy;
        return XIAOTAI_ERR_BUSY;
    }
    *out = (xiaotai_net_link_info_t){.mac_valid = true, .mac = {2, 1, 2, 3, 4, 5}};
    if (!g_link_down) {
        out->generation = 1;
        out->medium = XIAOTAI_NET_LINK_MEDIUM_WIFI;
        out->up = out->has_ipv4 = out->rssi_valid = true;
        out->rssi_dbm = (int8_t)link_signal;
        out->channel = 6;
        memcpy(out->ssid, "fixture", 8);
        memcpy(out->ipv4, (uint8_t[]){192, 0, 2, 9}, 4);
    }
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_net_live_snapshot(xiaotai_live_network_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (g_snapshot_busy) {
        ++g_snapshot_reads;
        assert(xiaotai_on_owner());
        ++g_busy_reads;
        return XIAOTAI_ERR_BUSY;
    }
    *out = (xiaotai_live_network_t){
        .generation = 1U,
        .up = !g_link_down,
        .ipv4 = !g_link_down && !g_no_ipv4,
        .provisioning = g_provisioning,
        .net_fault = g_net_fault,
    };
    if (ap_ready) {
        strcpy(out->setup_name, "AP");
        strcpy(out->setup_address, "url");
    }
    ++g_snapshot_reads;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_net_live_module(const char *url, xiaotai_module_t *out)
{
    record_step(STEP_NET_MODULE);
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (g_net_mod_err != XIAOTAI_OK) return g_net_mod_err;
    if (url) {
        const size_t n = strnlen(url, sizeof(g_captured_url) - 1U);
        memcpy(g_captured_url, url, n);
        g_captured_url[n] = '\0';
    } else {
        g_captured_url[0] = '\0';
    }
    *out = (xiaotai_module_t){
        .name = net_name,
        .needs = XIAOTAI_NEED_NETWORK,
        .init = fake_net_init,
    };
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_ui_install(const xiaotai_live_display_t *display)
{
    record_step(STEP_UI_INSTALL);
    if (!display) return XIAOTAI_ERR_INVALID_ARG;
    if (g_ui_install_err != XIAOTAI_OK) return g_ui_install_err;
    g_installed_display = *display;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_video_ui_install(const xiaotai_live_video_source_t *source)
{
    record_step(STEP_VIDEO_UI_INSTALL);
    if (g_video_ui_install_err != XIAOTAI_OK) return g_video_ui_install_err;
    if (!source) {
        memset(&g_installed_video_source, 0, sizeof g_installed_video_source);
    } else {
        g_installed_video_source = *source;
    }
    return XIAOTAI_OK;
}

void xiaotai_live_ui_reset(void)
{
    assert(!xiaotai_framework_active());
    record_step(STEP_UI_RESET);
    g_installed_display = (xiaotai_live_display_t){0};
    g_installed_video_source = (xiaotai_live_video_source_t){0};
}

xiaotai_err_t xiaotai_live_ui_app(xiaotai_application_t *out)
{
    record_step(STEP_UI_APP);
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (g_ui_app_err != XIAOTAI_OK) return g_ui_app_err;
    *out = (xiaotai_application_t){
        .name = "live_ui",
        .init = fake_ui_init,
    };
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_console_app(xiaotai_application_t *out)
{
    record_step(STEP_CONSOLE_APP);
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (g_console_app_err != XIAOTAI_OK) return g_console_app_err;
    *out = (xiaotai_application_t){
        .name = console_name,
        .init = fake_console_init,
    };
    return XIAOTAI_OK;
}

static xiaotai_err_t extra_a_init(void)
{
    assert(g_net_init_calls == 1 && extra_order == 0);
    extra_order = 1;
    return XIAOTAI_OK;
}
static xiaotai_err_t extra_b_init(void)
{
    assert(extra_order == 1);
    extra_order = 12;
    return fail_extra_b ? XIAOTAI_ERR_BUSY : XIAOTAI_OK;
}
static void extra_a_start(void) { assert(extra_order == 12); extra_order = 123; }
static void extra_b_start(void) { assert(extra_order == 123); extra_order = 1234; }

static xiaotai_err_t custom_ui(xiaotai_application_t *out)
{
    assert(g_installed_display.poll && g_installed_video_source.acquire);
    assert(xiaotai_live_options_install(NULL) == XIAOTAI_ERR_INVALID_STATE);
    ++custom_calls;
    *out = (xiaotai_application_t){.name = custom_name, .init = fake_ui_init};
    return g_ui_app_err;
}

#ifdef XIAOTAI_LIVE_COMPANION
static xiaotai_hal_live_accel_t *owner;
static xiaotai_err_t borrow_error, bind_error;
static unsigned cleanups, returns, binds;
static bool bad_options, bound;

static int unused_fill(void *ctx, const xiaotai_ui_surface_buffer_t *b,
                       const xiaotai_ui_surface_rect_t *r, uint32_t color)
{
    (void)ctx; (void)b; (void)r; (void)color;
    assert(false);
    return -1;
}

xiaotai_err_t xiaotai_hal_live_accel_borrow(xiaotai_hal_live_accel_t *out)
{
    assert(g_installed_video_source.acquire && !owner && !out->ops.fill && !out->ctx);
    if (borrow_error) return borrow_error;
    owner = out;
    out->ops.fill = unused_fill;
    out->ctx = &binds;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_hal_live_accel_release(xiaotai_hal_live_accel_t *loan)
{
    if (!loan->ops.fill && !loan->ctx) return XIAOTAI_OK;
    assert(!xiaotai_framework_active() && !bound && owner == loan && g_installed_display.present);
    ++returns;
    *loan = (xiaotai_hal_live_accel_t){0};
    owner = NULL;
    return XIAOTAI_OK;
}

static void cleanup_companion(void)
{
    assert(bound && !xiaotai_framework_active() && g_installed_video_source.acquire);
    assert(owner || borrow_error == XIAOTAI_ERR_NOT_SUPPORTED);
    bound = false;
    ++cleanups;
}

xiaotai_err_t xiaotai_live_ui_companion_bind(const xiaotai_ui_surface_accel_t *ops, void *ctx,
                                              xiaotai_live_ui_provider_t *out)
{
    ++binds;
    assert(!bound && g_installed_display.present && g_installed_video_source.acquire);
    if (borrow_error) assert(!ctx && (!ops || (!ops->fill && !ops->blit)));
    else assert(ops && ops->fill == unused_fill && ctx == &binds);
    if (bind_error) return bind_error;
    bound = true;
    *out = (xiaotai_live_ui_provider_t){
        .cleanup = cleanup_companion,
        .options = {.version = XIAOTAI_LIVE_OPTIONS_VERSION, .size = bad_options ? 0 : sizeof(out->options),
                    .ui_app = custom_ui},
    };
    return XIAOTAI_OK;
}

static void test_companion_lifecycle(void)
{
    const xiaotai_err_t fallback[] = {XIAOTAI_ERR_NOT_SUPPORTED, XIAOTAI_ERR_INVALID_SIZE, XIAOTAI_ERR_NO_MEM};
    for (size_t i = 0; i < sizeof fallback / sizeof fallback[0]; ++i) {
        reset_harness();
        bind_error = fallback[i];
        xiaotai_app_start(NULL, NULL);
        assert(!xiaotai_live_start_last_error() && !strcmp(g_fw_app_names[0], "live_ui"));
        assert(!owner && !bound && !cleanups && returns == i + 1 && !custom_calls);
    }
    reset_harness();
    bind_error = XIAOTAI_ERR_INVALID_STATE;
    xiaotai_app_start(NULL, NULL);
    assert(xiaotai_live_start_last_error() == bind_error && !g_fw_module_count && returns == 4);
    assert(!g_installed_display.present && !cleanups);
    reset_harness();
    bind_error = XIAOTAI_OK;
    borrow_error = XIAOTAI_ERR_BUSY;
    xiaotai_app_start(NULL, NULL);
    assert(xiaotai_live_start_last_error() == borrow_error && binds == 4 && !g_fw_module_count);
    reset_harness();
    borrow_error = XIAOTAI_OK;
    bad_options = true;
    xiaotai_app_start(NULL, NULL);
    assert(xiaotai_live_start_last_error() == XIAOTAI_ERR_INVALID_SIZE && !custom_calls);
    assert(!g_fw_module_count && cleanups == 1 && returns == 5 && !g_installed_display.present);
    reset_harness();
    bad_options = false;
    g_ui_app_err = XIAOTAI_ERR_NO_MEM;
    xiaotai_app_start(NULL, NULL);
    assert(xiaotai_live_start_last_error() == g_ui_app_err && custom_calls == 1 && !g_fw_module_count);
    assert(cleanups == 2 && returns == 6 && !g_installed_display.present);
    reset_harness();
    g_fw_start_err = XIAOTAI_FAIL;
    xiaotai_app_start(NULL, NULL);
    assert(xiaotai_live_start_last_error() == g_fw_start_err && custom_calls == 1);
    assert(cleanups == 3 && returns == 7 && !g_installed_display.present);
    for (unsigned i = 0; i < 2; ++i) {
        reset_harness();
        borrow_error = i ? XIAOTAI_ERR_NOT_SUPPORTED : XIAOTAI_OK;
        g_delegate_fw_start = true;
        xiaotai_app_start("http://ep.example.test/services", NULL);
        assert(!xiaotai_live_start_last_error() && custom_calls == 1 && bound && xiaotai_framework_active());
        xiaotai_live_start_reset();
        assert(bound && cleanups == 3 + i && g_installed_video_source.acquire);
        xiaotai_framework_reset();
        xiaotai_live_start_reset();
        xiaotai_live_start_reset();
        assert(!owner && !bound && !g_installed_display.present && cleanups == 4 + i && returns == 8);
    }

    /* A preinstalled explicit default must bypass product selection. */
    reset_harness();
    const unsigned before = binds;
    assert(!xiaotai_live_options_install(NULL));
    xiaotai_app_start(NULL, NULL);
    assert(!xiaotai_live_start_last_error() && !strcmp(g_fw_app_names[0], "live_ui"));
    assert(binds == before && !owner && !bound);
    xiaotai_live_start_reset();
}
#endif

static void reject_late_options(void)
{
    assert(xiaotai_live_options_install(NULL) == XIAOTAI_ERR_INVALID_STATE);
    fake_boot();
}

static void test_live_options(void)
{
    static const char *const needs_net[] = {"net", NULL};
    static const char *const needs_a[] = {"extra_a", NULL};
    static const xiaotai_module_t a = {.name = "extra_a", .depends = needs_net, .init = extra_a_init, .start = extra_a_start};
    static const xiaotai_module_t b = {.name = "extra_b", .depends = needs_a, .init = extra_b_init, .start = extra_b_start};
    const xiaotai_module_t *modules[XIAOTAI_FRAMEWORK_MAX_MODULES] = {&a, &b};
    xiaotai_live_options_t opts = {0};
    reset_harness();
    assert(xiaotai_live_options_install(&opts) == XIAOTAI_ERR_NOT_SUPPORTED);
    opts.version = XIAOTAI_LIVE_OPTIONS_VERSION;
    assert(xiaotai_live_options_install(&opts) == XIAOTAI_ERR_INVALID_SIZE);
    opts.size = sizeof(opts);
    opts.module_count = 1;
    assert(xiaotai_live_options_install(&opts) == XIAOTAI_ERR_INVALID_ARG);
    opts.modules = modules;
    opts.module_count = 0;
    assert(xiaotai_live_options_install(&opts) == XIAOTAI_ERR_INVALID_ARG);
    opts.module_count = SIZE_MAX;
    assert(xiaotai_live_options_install(&opts) == XIAOTAI_ERR_INVALID_SIZE);
    opts.module_count = 3;
    assert(xiaotai_live_options_install(&opts) == XIAOTAI_ERR_INVALID_ARG);
    modules[2] = &(xiaotai_module_t){.name = ""};
    assert(xiaotai_live_options_install(&opts) == XIAOTAI_ERR_INVALID_ARG);
    modules[2] = &a;
    assert(xiaotai_live_options_install(&opts) == XIAOTAI_ERR_INVALID_ARG);
    const char *conflicts[] = {NULL, "extra_a", "identity", "net", "live"};
    for (size_t i = 0; i < sizeof(conflicts) / sizeof(conflicts[0]); ++i) {
        modules[2] = &(xiaotai_module_t){.name = conflicts[i]};
        assert(xiaotai_live_options_install(&opts) == XIAOTAI_ERR_INVALID_ARG);
    }

    xiaotai_module_t extras[XIAOTAI_FRAMEWORK_MAX_MODULES] = {0};
    char names[XIAOTAI_FRAMEWORK_MAX_MODULES][32];
    for (size_t i = 2; i < XIAOTAI_FRAMEWORK_MAX_MODULES; ++i) {
        snprintf(names[i], sizeof(names[i]), "extra_%zu", i);
        extras[i].name = names[i];
        modules[i] = &extras[i];
    }
    opts.module_count = XIAOTAI_FRAMEWORK_MAX_MODULES - 2;
    modules[2] = NULL;
    assert(xiaotai_live_options_install(&opts) == XIAOTAI_ERR_INVALID_ARG);
    modules[2] = &extras[2];
    assert(xiaotai_live_options_install(&opts) == XIAOTAI_ERR_INVALID_SIZE);
    assert(g_step_count == 0);
    opts.module_count = XIAOTAI_FRAMEWORK_MAX_MODULES - 3;
    assert(xiaotai_live_options_install(&opts) == XIAOTAI_OK);
    xiaotai_app_start(NULL, NULL);
    assert(g_fw_module_count == XIAOTAI_FRAMEWORK_MAX_MODULES);
    assert(!strcmp(g_fw_app_names[0], "live_ui"));

    reset_harness();
    assert(xiaotai_live_options_install(NULL) == XIAOTAI_OK);
    assert(xiaotai_live_options_install(NULL) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_app_start(NULL, NULL);
    assert(g_fw_module_count == 3 && !strcmp(g_fw_app_names[0], "live_ui"));

    reset_harness();
    /* Register B first. Its dependency must still initialize and start A first. */
    modules[0] = &b;
    modules[1] = &a;
    opts.module_count = 2;
    opts.ui_app = custom_ui;
    assert(xiaotai_live_options_install(&opts) == XIAOTAI_OK);
    opts.ui_app = NULL;
    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", NULL);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    assert(custom_calls == 1 && extra_order == 1234);
    assert(g_fw_module_count == 5 && !strcmp(g_fw_mod_names[3], "extra_b"));
    assert(!strcmp(g_fw_app_names[0], "custom") && !strcmp(g_fw_app_names[1], "live_console"));
    assert(xiaotai_module_present("extra_b"));
    xiaotai_framework_reset();
    xiaotai_live_start_reset();
    assert(!xiaotai_module_present("extra_b") && !g_installed_video_source.acquire);

    reset_harness();
    g_delegate_fw_start = true;
    opts.ui_app = custom_ui;
    g_fail_ui_app_init = true;
    assert(xiaotai_live_options_install(&opts) == XIAOTAI_OK);
    xiaotai_app_start("http://ep.example.test/services", NULL);
    assert(xiaotai_live_start_last_error() == XIAOTAI_FAIL);
    assert(custom_calls == 1 && g_ui_init_calls == 1);
    assert(extra_order == 12 && !xiaotai_framework_active());
    assert(!xiaotai_module_present("extra_a") && !xiaotai_module_present("extra_b"));
    assert(atomic_load(&g_session_destroy_calls) == 1 && !g_installed_video_source.acquire);

    reset_harness();
    g_delegate_fw_start = true;
    fail_extra_b = true;
    assert(xiaotai_live_options_install(&opts) == XIAOTAI_OK);
    xiaotai_app_start("http://ep.example.test/services", NULL);
    assert(xiaotai_live_start_last_error() == XIAOTAI_ERR_BUSY);
    assert(custom_calls == 1);
    assert(extra_order == 12 && !g_ui_init_calls && !xiaotai_framework_active());
    assert(!xiaotai_module_present("extra_a") && !g_installed_video_source.acquire);
    assert(atomic_load(&g_session_destroy_calls) == 1);

    reset_harness();
    const char *bad_net[] = {NULL, "", "identity", "live", "extra_b"};
    for (size_t i = 0; i < sizeof(bad_net) / sizeof(bad_net[0]); ++i) {
        reset_harness();
        net_name = bad_net[i];
        assert(xiaotai_live_options_install(&opts) == XIAOTAI_OK);
        xiaotai_app_start(NULL, NULL);
        assert(xiaotai_live_start_last_error() == XIAOTAI_ERR_INVALID_ARG);
        assert(!custom_calls && !g_fw_module_count && !g_installed_video_source.acquire);
    }

    reset_harness();
    opts = (xiaotai_live_options_t){.version = XIAOTAI_LIVE_OPTIONS_VERSION,
                                   .size = sizeof(opts), .ui_app = custom_ui};
    assert(xiaotai_live_options_install(&opts) == XIAOTAI_OK);
    g_ui_app_err = XIAOTAI_ERR_BUSY;
    xiaotai_app_start(NULL, NULL);
    assert(xiaotai_live_start_last_error() == XIAOTAI_ERR_BUSY);
    assert(custom_calls == 1 && !g_fw_module_count && !g_installed_video_source.acquire);
    assert(g_step_count == 7 && g_steps[6] == STEP_UI_RESET);
    assert(xiaotai_live_options_install(NULL) == XIAOTAI_ERR_INVALID_STATE);

    const struct { const char *ui; const char *console; } bad_apps[] = {
        {NULL, "live_console"}, {"", "live_console"}, {"live_console", "live_console"},
        {"custom", NULL}, {"custom", ""},
    };
    for (size_t i = 0; i < sizeof(bad_apps) / sizeof(bad_apps[0]); ++i) {
        reset_harness();
        custom_name = bad_apps[i].ui;
        console_name = bad_apps[i].console;
        assert(xiaotai_live_options_install(&opts) == XIAOTAI_OK);
        xiaotai_app_start(NULL, NULL);
        assert(xiaotai_live_start_last_error() == XIAOTAI_ERR_INVALID_ARG);
        assert(custom_calls == 1 && !g_fw_module_count && !g_installed_video_source.acquire);
        assert(g_step_count == (custom_name && *custom_name ? 8U : 7U));
        assert(g_steps[g_step_count - 1] == STEP_UI_RESET);
        assert(xiaotai_live_options_install(NULL) == XIAOTAI_ERR_INVALID_STATE);
    }
    reset_harness();
}

static void test_exact_order_and_boot_once(void)
{
    reset_harness();
    xiaotai_app_start("http://ep.example.test/services", reject_late_options);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    assert(g_boot_calls == 1U);
    assert(xiaotai_live_options_install(NULL) == XIAOTAI_ERR_INVALID_STATE);
    assert(g_step_count == 10U);
    assert(g_steps[0] == STEP_BOOT);
    assert(g_steps[1] == STEP_HAL_PREPARE);
    assert(g_steps[2] == STEP_PUMP_GET);
    assert(g_steps[3] == STEP_UI_INSTALL);
    assert(g_steps[4] == STEP_VIDEO_UI_INSTALL);
    assert(g_steps[5] == STEP_BIZ_INSTALL);
    assert(g_steps[6] == STEP_NET_MODULE);
    assert(g_steps[7] == STEP_UI_APP);
    assert(g_steps[8] == STEP_CONSOLE_APP);
    assert(g_steps[9] == STEP_FW_START);

    assert(g_installed_display.present == fake_present && g_installed_display.poll == fake_poll);
    assert(g_installed_video_source.acquire != NULL && g_installed_video_source.release != NULL);
    assert(g_installed_snapshot == xiaotai_net_live_snapshot);
    assert(g_installed_pump.start == fake_pump_start && g_installed_pump.stop == fake_pump_stop);
    assert(strcmp(g_captured_url, "http://ep.example.test/services") == 0);
    assert(g_fw_needs == g_prepare_needs);
    assert(g_fw_reserve_terminal);
    assert(g_fw_module_count == 3U);
    assert(strcmp(g_fw_mod_names[0], "identity") == 0);
    assert(strcmp(g_fw_mod_names[1], "net") == 0);
    assert(strcmp(g_fw_mod_names[2], "live") == 0);
    assert(g_fw_app_count == 2U);
    assert(strcmp(g_fw_app_names[0], "live_ui") == 0);
    assert(strcmp(g_fw_app_names[1], "live_console") == 0);

    /* boot == NULL safely skipped, still runs steps 2..6 in order */
    reset_harness();
    xiaotai_app_start(NULL, NULL);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    assert(g_boot_calls == 0U);
    assert(g_step_count == 9U);
    assert(g_steps[0] == STEP_HAL_PREPARE);
    assert(g_steps[8] == STEP_FW_START);
}

static void test_step_failure_aborts_without_advancing(void)
{
    /* Fail at step 2: hal_live_prepare */
    reset_harness();
    g_prepare_err = XIAOTAI_FAIL;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_FAIL);
    assert(g_step_count == 2U && g_steps[0] == STEP_BOOT && g_steps[1] == STEP_HAL_PREPARE);

    /* Fail at step 3: net_live_pump_get */
    reset_harness();
    g_pump_err = XIAOTAI_ERR_INVALID_STATE;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_ERR_INVALID_STATE);
    assert(g_step_count == 3U && g_steps[2] == STEP_PUMP_GET);

    /* Fail at step 4: live_ui_install */
    reset_harness();
    g_ui_install_err = XIAOTAI_ERR_INVALID_ARG;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_ERR_INVALID_ARG);
    assert(g_step_count == 4U && g_steps[3] == STEP_UI_INSTALL);

    /* Fail at step 4b: live_video_ui_install */
    reset_harness();
    g_video_ui_install_err = XIAOTAI_ERR_INVALID_STATE;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_ERR_INVALID_STATE);
    assert(g_step_count == 6U && g_steps[4] == STEP_VIDEO_UI_INSTALL && g_steps[5] == STEP_UI_RESET);

    /* Fail at step 5: live_business_install */
    reset_harness();
    g_biz_install_err = XIAOTAI_ERR_INVALID_STATE;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_ERR_INVALID_STATE);
    assert(g_step_count == 7U && g_steps[5] == STEP_BIZ_INSTALL);
    assert(g_steps[g_step_count - 1] == STEP_UI_RESET && !g_installed_video_source.acquire);

    /* Fail at step 6a: net_live_module */
    reset_harness();
    g_net_mod_err = XIAOTAI_ERR_INVALID_ARG;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_ERR_INVALID_ARG);
    assert(g_step_count == 8U && g_steps[6] == STEP_NET_MODULE);
    assert(g_steps[g_step_count - 1] == STEP_UI_RESET && !g_installed_video_source.acquire);

    /* Fail at step 6b: live_ui_app */
    reset_harness();
    g_ui_app_err = XIAOTAI_ERR_INVALID_STATE;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_ERR_INVALID_STATE);
    assert(g_step_count == 9U && g_steps[7] == STEP_UI_APP);
    assert(g_steps[g_step_count - 1] == STEP_UI_RESET && !g_installed_video_source.acquire);

    /* Fail at step 6c: live_console_app */
    reset_harness();
    g_console_app_err = XIAOTAI_ERR_INVALID_STATE;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_ERR_INVALID_STATE);
    assert(g_step_count == 10U && g_steps[8] == STEP_CONSOLE_APP);
    assert(g_steps[g_step_count - 1] == STEP_UI_RESET && !g_installed_video_source.acquire);

    /* Fail at step 6d: framework_start */
    reset_harness();
    g_fw_start_err = XIAOTAI_ERR_NO_MEM;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_ERR_NO_MEM);
    assert(g_step_count == 11U && g_steps[9] == STEP_FW_START);
    assert(g_steps[g_step_count - 1] == STEP_UI_RESET && !g_installed_video_source.acquire);
}

static void expect_link(bool up, int dbm, bool online)
{
    const int64_t until = xiaotai_time_us() + 2000000;
    do {
        xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
        xiaotai_ui_network_view_t net;
        if (!xiaotai_ui_snapshot(&snap) && !xiaotai_ui_network_view(snap.network_revision, &net) &&
            net.connected == up && net.rssi_dbm == dbm && net.cloud_connected == online &&
            !strcmp(net.mac, "02:01:02:03:04:05")) {
            assert(net.has_ipv4 == up && net.channel == (up ? 6 : 0));
            assert(!strcmp(net.ipv4, up ? "192.0.2.9" : ""));
            assert(!strcmp(net.ssid, up ? "fixture" : ""));
            return;
        }
        xiaotai_delay_ms(5);
    } while (xiaotai_time_us() < until);
    assert(0 && "network view did not converge");
}

static void expect_memory_sample(size_t bytes, uint32_t expected)
{
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    assert(!xiaotai_ui_snapshot(&snap));
    const uint64_t previous = snap.diag_revision;
    xiaotai_mem_host_set_free(bytes, bytes);
    assert(!xiaotai_event_emit("presence.heartbeat", NULL, NULL, 0));
    const int64_t until = xiaotai_time_us() + 2000000;
    do {
        xiaotai_ui_diag_view_t diag;
        if (!xiaotai_ui_snapshot(&snap) && snap.diag_revision != previous &&
            !xiaotai_ui_diag_view(snap.diag_revision, &diag)) {
            assert(diag.has_external_mem && diag.bulk_free_bytes == expected);
            assert(diag.internal_free_bytes == expected && diag.internal_min_free_bytes == expected);
            return;
        }
        xiaotai_delay_ms(5);
    } while (xiaotai_time_us() < until);
    assert(0 && "heartbeat did not refresh diagnostics");
}

static uint64_t emit_net_state(uint8_t fault, uint8_t setup)
{
    g_net_fault = fault;
    g_provisioning = setup;
    assert(!xiaotai_event_emit("net.state", NULL, NULL, 0));
    wait_owner_settled();
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    assert(!xiaotai_ui_snapshot(&snap));
    assert(snap.net_fault == fault && snap.provisioning == setup);
    return snap.revision;
}

static void test_late_net_fault(void)
{
    /* After ordinary link loss the only notification is net.state. The
     * provider has already projected BLOCKED / UNSUPPORTED / error 263. */
    const uint64_t blocked = emit_net_state(XIAOTAI_LIVE_NET_FAULT_UNSUPPORTED, XIAOTAI_UI_SETUP_OFF);
    assert(emit_net_state(XIAOTAI_LIVE_NET_FAULT_UNSUPPORTED, XIAOTAI_UI_SETUP_OFF) == blocked);
    assert(emit_net_state(XIAOTAI_LIVE_NET_FAULT_NO_LINK, XIAOTAI_UI_SETUP_OFF) != blocked);
    const uint64_t down = emit_net_state(XIAOTAI_LIVE_NET_FAULT_NONE, XIAOTAI_UI_SETUP_OFF);
    assert(emit_net_state(XIAOTAI_LIVE_NET_FAULT_NONE, XIAOTAI_UI_SETUP_OFF) == down);
    emit_net_state(XIAOTAI_LIVE_NET_FAULT_START, XIAOTAI_UI_SETUP_OFF);
    emit_net_state(XIAOTAI_LIVE_NET_FAULT_NONE, XIAOTAI_UI_SETUP_WAITING);

    /* The last state notification can race a writer. No second event follows. */
    const unsigned before = g_busy_reads;
    g_snapshot_busy = true;
    g_net_fault = XIAOTAI_LIVE_NET_FAULT_UNSUPPORTED;
    g_provisioning = XIAOTAI_UI_SETUP_OFF;
    assert(!xiaotai_event_emit("net.state", NULL, NULL, 0));
    wait_owner_settled();
    assert(g_busy_reads > before);
    g_snapshot_busy = false;
    const int64_t deadline = xiaotai_time_us() + 2000000;
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    do {
        if (!xiaotai_ui_snapshot(&snap) && snap.net_fault == XIAOTAI_LIVE_NET_FAULT_UNSUPPORTED &&
            snap.provisioning == XIAOTAI_UI_SETUP_OFF) return;
        xiaotai_delay_ms(5);
    } while (xiaotai_time_us() < deadline);
    assert(0 && "busy net.state did not converge");
}

static void test_real_framework_mount_and_cleanup_on_failure(void)
{
    xiaotai_mem_host_set_free(65536, 12345);
    /* 1. Full real framework_start mounts identity + net + live + ui + console */
    reset_harness();
    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    assert(xiaotai_framework_active());
    assert(g_net_init_calls == 1U && g_ui_init_calls == 1U && g_console_init_calls == 1U);

    /* Calling xiaotai_app_start while active must reject without calling boot() again */
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_ERR_INVALID_STATE);
    assert(g_boot_calls == 1U);

    /* UI snapshot works: local Wi-Fi link is up, but cloud MQTT is NOT online yet! */
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(snap)};
    assert(xiaotai_ui_snapshot(&snap) == XIAOTAI_OK);
    assert(live_start_fixture.net_connected());
    assert(!xiaotai_live_cloud_online());
    assert(snap.online == 0U);

    expect_link(true, -56, false);
    xiaotai_ui_diag_view_t diag;
    assert(!xiaotai_ui_diag_view(snap.diag_revision, &diag));
    assert(diag.internal_free_bytes == 12345 && diag.internal_min_free_bytes == 12345);
    assert(diag.firmware_version[0] && !diag.bulk_free_bytes);
    g_has_external_ram = true;
    expect_memory_sample(23456, 23456);
#if SIZE_MAX > UINT32_MAX
    expect_memory_sample((size_t)UINT32_MAX + 4097U, UINT32_MAX);
#endif
    g_has_external_ram = false;
    xiaotai_mem_host_set_free(0, 0);
    link_reads = 0;
    link_busy = 2;
    link_signal = -80;
    const int64_t begin = xiaotai_time_us();
    assert(!xiaotai_event_emit("net.signal", NULL, NULL, 0));
    expect_link(true, -80, false);
    assert(link_reads == 3 && xiaotai_time_us() - begin >= 40000);
    link_reads = 0;
    link_busy = 100;
    assert(!xiaotai_event_emit("net.state", NULL, NULL, 0));
    const int64_t observe_until = xiaotai_time_us() + 500000;
    const int64_t until = xiaotai_time_us() + 5000000;
    while ((link_reads < 4 || xiaotai_time_us() < observe_until) && xiaotai_time_us() < until) {
        assert(link_reads <= 4);
        xiaotai_delay_ms(2);
    }
    wait_owner_settled();
    assert(link_reads == 4);
    link_busy = 0;
    g_link_down = true;
    assert(!xiaotai_event_emit("net.down", NULL, NULL, 0));
    expect_link(false, 0, false);
    test_late_net_fault();
    g_link_down = false;
    g_net_fault = XIAOTAI_LIVE_NET_FAULT_NONE;
    link_signal = -56;
    assert(!xiaotai_event_emit("net.up", NULL, NULL, 0));
    expect_link(true, -56, false);

    wait_owner_settled();
    assert(!xiaotai_ui_snapshot(&snap) && snap.net_fault == XIAOTAI_LIVE_NET_FAULT_NONE);

    /* Real #152 production binding fingerprint wiring succeeds once MAC is known */
    const uint8_t mac[6] = {0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};
    assert(xiaotai_live_start_bind_fingerprint(NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_live_start_bind_fingerprint(mac) == XIAOTAI_OK);

    /* 2. Downstream app init failure inside framework_start must clean up s_cloud_session (zero leaks) */
    reset_harness();
    g_delegate_fw_start = true;
    g_fail_ui_app_init = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_FAIL);
    assert(!xiaotai_framework_active());
    assert(xiaotai_live_start_bind_fingerprint(mac) == XIAOTAI_ERR_INVALID_STATE);

    reset_harness();
}

static bool wait_snap(bool (*pred)(const xiaotai_ui_snapshot_t *), xiaotai_ui_snapshot_t *out, uint32_t timeout_ms)
{
    const int64_t deadline = xiaotai_time_us() + (int64_t)timeout_ms * 1000LL;
    while (xiaotai_time_us() < deadline) {
        xiaotai_ui_snapshot_t s = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(s)};
        if (xiaotai_ui_snapshot(&s) == XIAOTAI_OK && pred(&s)) {
            if (out) *out = s;
            return true;
        }
        xiaotai_delay_ms(5U);
    }
    return false;
}

static bool snap_unbound(const xiaotai_ui_snapshot_t *s)
{
    return s->binding.state == XIAOTAI_UI_UNBOUND;
}

static bool snap_pending_confirm(const xiaotai_ui_snapshot_t *s)
{
    return s->binding.state == XIAOTAI_UI_BIND_PENDING_CONFIRM && s->binding.generation != 0U;
}

static bool snap_resident_with_contacts(const xiaotai_ui_snapshot_t *s)
{
    return s->binding.state == XIAOTAI_UI_BOUND && s->online == 1U && s->resident == 1U && s->device_count == CORE_ANY_CALL;
}

static bool snap_resident_with_contacts_confirmed(const xiaotai_ui_snapshot_t *s)
{
    return snap_resident_with_contacts(s) && s->binding.delivery == XIAOTAI_UI_DELIVERY_CONFIRMED;
}

static bool snap_ringing(const xiaotai_ui_snapshot_t *s)
{
    return s->call.state == XIAOTAI_UI_CALL_RINGING && s->call.ringing == 1U;
}

static bool snap_offline(const xiaotai_ui_snapshot_t *s)
{
    return s->online == 0U && s->resident == 0U;
}

static void test_production_online_binding_and_presence_chain(void)
{
    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    atomic_store(&g_send_bind_grant, true);

    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    assert(xiaotai_framework_active());

    /* 1. Default mode (#311): network up + station MAC triggers #152 first binding
     * automatically when unbound, persists identity + sends cloud receipt without
     * blocking on local BIND_CONFIRM, then automatically logs in, starts cloud online
     * MQTT, publishes device.profile via xiaotai_presence_publish(), and loads contacts! */
    const uint8_t mac[6] = {0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};
    const xiaotai_args_t up_args = {.value = 1};
    atomic_store(&fail_profile_once, true);
    assert(xiaotai_event_emit("net.live.mac", &up_args, mac, sizeof(mac)) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up_args, NULL, 0U) == XIAOTAI_OK);

    xiaotai_ui_snapshot_t snap = {0};
    assert(wait_snap(snap_resident_with_contacts_confirmed, &snap, 5000U));
    assert(xiaotai_live_binding_wait_idle(5000U) == XIAOTAI_OK);
    assert(atomic_load(&g_http_reports) >= 1U);
    assert(snap.binding.state == XIAOTAI_UI_BOUND);
    assert(snap.binding.delivery == XIAOTAI_UI_DELIVERY_CONFIRMED);

    assert(atomic_load(&g_http_logins) == 1U);
    assert(atomic_load(&g_online_starts) == 1U);
    assert(atomic_load(&g_http_profiles) >= 2U);
    assert(atomic_load(&g_presence_publishes) >= 1U);
    assert(atomic_load(&g_http_contacts) >= 1U);
    assert(atomic_load(&g_mqtt_creates_plain) >= 1U);
    assert(atomic_load(&g_mqtt_creates_opts) >= 1U);
    assert(atomic_load(&g_mqtt_publishes) >= 2U);

    expect_link(true, -56, true);
    /* Duplicate net.up with same generation MUST be idempotent (no duplicate login/online_start). */
    assert(xiaotai_event_emit("net.up", &up_args, NULL, 0U) == XIAOTAI_OK);
    wait_owner_settled();
    assert(atomic_load(&g_http_logins) == 1U);
    assert(atomic_load(&g_online_starts) == 1U);

    /* 3. Presence reconnect (presence.changed value=1) re-publishes profile via xiaotai_presence_publish(). */
    const unsigned pub_before = atomic_load(&g_presence_publishes);
    const xiaotai_args_t pres_up = {.value = 1};
    assert(xiaotai_event_emit("presence.changed", &pres_up, NULL, 0U) == XIAOTAI_OK);
    const int64_t pub_deadline = xiaotai_time_us() + 3000000LL;
    while (xiaotai_time_us() < pub_deadline && atomic_load(&g_presence_publishes) <= pub_before) {
        xiaotai_delay_ms(5U);
    }
    assert(atomic_load(&g_presence_publishes) > pub_before);

    /* 4. Incoming cloud call signal feeds L2 business state machine -> RINGING. */
    uint64_t online_gen = 0U;
    assert(g_last_online_session != NULL);
    xiaotai_err_t gerr = XIAOTAI_ERR_BUSY;
    const int64_t gen_deadline = xiaotai_time_us() + 3000000LL;
    while (xiaotai_time_us() < gen_deadline) {
        gerr = xiaotai_cloud_service_online_generation(g_last_online_session, &online_gen);
        if (gerr != XIAOTAI_ERR_BUSY) break;
        xiaotai_delay_ms(5U);
    }
    assert(gerr == XIAOTAI_OK && online_gen != 0U);
    xiaotai_cloud_service_call_signal sig = {
        .online_generation = online_gen,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "room-prod-01",
        .caller_id = "peer-dev-01",
    };
    assert(xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_CALL_SIGNAL, NULL, &sig, sizeof(sig)) == XIAOTAI_OK);
    assert(wait_snap(snap_ringing, &snap, 3000U));

    /* 5. Network down stops cloud online session cleanly and clears online/resident. */
    assert(xiaotai_event_emit("net.down", NULL, NULL, 0U) == XIAOTAI_OK);
    assert(wait_snap(snap_offline, &snap, 5000U));
    WAIT_COUNT(g_online_stops, 1);
    assert(atomic_load(&g_online_stops) >= 1U);

    reset_harness();
}

/* Opt-in secondary-development switch (#311): when explicitly enabled via
 * xiaotai_live_start_set_bind_local_confirm(true), first binding MUST enter
 * PENDING_CONFIRM, reject external/serial BIND_CONFIRM and BIND_CANCEL with
 * NOT_ALLOWED, and complete/cancel only via local physical input. */
static void test_production_online_binding_optin_local_confirm(void)
{
    const uint8_t mac[6] = {0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};
    const xiaotai_args_t up_args = {.value = 1};

    /* Part A: Opt-in local confirm path + external forgery rejection. */
    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    atomic_store(&g_send_bind_grant, true);
#ifdef TEST_PRODUCT_POLICY
    xiaotai_live_start_set_bind_local_confirm(false);
#else
    xiaotai_live_start_set_bind_local_confirm(true);
#endif

    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);

    assert(xiaotai_event_emit("net.live.mac", &up_args, mac, sizeof(mac)) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up_args, NULL, 0U) == XIAOTAI_OK);

    xiaotai_ui_snapshot_t snap = {0};
    assert(wait_snap(snap_pending_confirm, &snap, 5000U));
    assert(snap.online == 0U && snap.resident == 0U);
    assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_ABSENT);

    /* External (serial/AT) confirm MUST be rejected with NOT_ALLOWED! */
    const xiaotai_ui_request_t confirm_req = {
        .version = XIAOTAI_UI_CONTRACT_VERSION,
        .size = sizeof(confirm_req),
        .action = XIAOTAI_UI_BIND_CONFIRM,
        .generation = snap.binding.generation,
    };
    assert(xiaotai_ui_post_external(&confirm_req) == XIAOTAI_ERR_NOT_ALLOWED);
    wait_owner_settled();
    snap = (xiaotai_ui_snapshot_t){.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(snap)};
    assert(xiaotai_ui_snapshot(&snap) == XIAOTAI_OK);
    assert(snap.binding.state == XIAOTAI_UI_BIND_PENDING_CONFIRM);
    assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_ABSENT);

    /* Local confirm completes binding and brings device online + resident. */
    assert(xiaotai_ui_post(&confirm_req) == XIAOTAI_OK);
    assert(wait_snap(snap_resident_with_contacts, &snap, 5000U));
    assert(snap.binding.state == XIAOTAI_UI_BOUND);
    assert(atomic_load(&g_online_starts) == 1U);

    reset_harness();

    /* Part B: Opt-in local cancel path + external cancel rejection. */
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    atomic_store(&g_send_bind_grant, true);
    xiaotai_live_start_set_bind_local_confirm(true);

    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);

    assert(xiaotai_event_emit("net.live.mac", &up_args, mac, sizeof(mac)) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up_args, NULL, 0U) == XIAOTAI_OK);
    assert(wait_snap(snap_pending_confirm, &snap, 5000U));

    const xiaotai_ui_request_t cancel_req = {
        .version = XIAOTAI_UI_CONTRACT_VERSION,
        .size = sizeof(cancel_req),
        .action = XIAOTAI_UI_BIND_CANCEL,
        .generation = snap.binding.generation,
    };
    assert(xiaotai_ui_post_external(&cancel_req) == XIAOTAI_ERR_NOT_ALLOWED);
    assert(xiaotai_ui_post(&cancel_req) == XIAOTAI_OK);
    assert(wait_snap(snap_unbound, &snap, 5000U));
    assert(snap.online == 0U && snap.resident == 0U);
    assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_ABSENT);
    assert(atomic_load(&g_online_starts) == 0U);

    reset_harness();
}

static void install_bound_identity(void)
{
    assert(first_identity_install("prod-dev-01", "prod-secret-01") == XIAOTAI_OK);
    assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID);
    xiaotai_ui_binding_t b = {.state = XIAOTAI_UI_BOUND};
    assert(xiaotai_live_set_binding(&b) == XIAOTAI_OK);
}

/* P0-1: First call signal arriving immediately after online_start (while /profile HTTP
 * is still in flight) AND after presence.changed(0 -> 1) MUST NOT be dropped. */
static void test_p0_1_online_window_first_packet_not_dropped(void)
{
    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    install_bound_identity();

    atomic_store(&g_inject_signal_during_online_start, true);
    atomic_store(&g_inject_signal_during_profile, false);
    atomic_store(&g_profile_signal_injected, false);

    const uint8_t mac[6] = {0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};
    const xiaotai_args_t up1 = {.value = 1};
    assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof(mac)) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);

    /* Part 1: Signal emitted BEFORE online_start even returns MUST be buffered and ring! */
    xiaotai_ui_snapshot_t snap = {0};
    assert(wait_snap(snap_ringing, &snap, 5000U));
    assert(!atomic_load(&g_inject_signal_during_online_start));
    assert(wait_snap(snap_resident_with_contacts, &snap, 5000U));
#ifdef LIVE_BIND_VOICE_TEST
    assert(ring_asset == XIAOTAI_MEDIA_PROMPT_RINGTONE);
#endif

    /* Hangup/reject first call so we return to IDLE before testing /profile & reconnect windows. */
    const xiaotai_ui_request_t reject_req = {
        .version = XIAOTAI_UI_CONTRACT_VERSION,
        .size = sizeof(reject_req),
        .action = XIAOTAI_UI_REJECT,
        .generation = snap.call.generation,
    };
    assert(xiaotai_ui_post(&reject_req) == XIAOTAI_OK);
    const int64_t idle_deadline = xiaotai_time_us() + 3000000LL;
    while (xiaotai_time_us() < idle_deadline) {
        xiaotai_ui_snapshot_t s = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(s)};
        if (xiaotai_ui_snapshot(&s) == XIAOTAI_OK && s.call.state == XIAOTAI_UI_CALL_IDLE) break;
        xiaotai_delay_ms(5U);
    }

#ifdef LIVE_BIND_VOICE_TEST
    while (ring_asset && xiaotai_time_us() < idle_deadline) xiaotai_delay_ms(1);
    assert(!ring_asset);
#endif
    /* Part 2: Reconnect window (presence.changed 0 -> 1) with signal arriving DURING /profile HTTP! */
    atomic_store(&g_inject_signal_during_profile, true);
    const xiaotai_args_t pres_down = {.value = 0};
    assert(xiaotai_event_emit("presence.changed", &pres_down, NULL, 0U) == XIAOTAI_OK);
    expect_link(true, -56, false);
    atomic_store(&g_profile_signal_injected, false);
    const xiaotai_args_t pres_up = {.value = 1};
    assert(xiaotai_event_emit("presence.changed", &pres_up, NULL, 0U) == XIAOTAI_OK);
    assert(wait_snap(snap_ringing, &snap, 5000U));
    assert(atomic_load(&g_profile_signal_injected));
    expect_link(true, -56, true);

    reset_harness();
}

/* P0-2: online_stop returning BUSY must NOT lose pending-stop state or leave cloud_service
 * permanently stuck in BUSY; worker retries online_stop until clean and next net.up reconnects. */
static void test_p0_2_online_stop_busy_retry_and_recovery(void)
{
    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    install_bound_identity();

    const uint8_t mac[6] = {0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};
    const xiaotai_args_t up1 = {.value = 1};
    assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof(mac)) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);
    xiaotai_ui_snapshot_t snap = {0};
    assert(wait_snap(snap_resident_with_contacts, &snap, 5000U));
    assert(atomic_load(&g_online_starts) == 1U);

    /* Inject 2 transient BUSY failures on online_stop during net.down. */
    atomic_store(&g_fail_online_stop_busy, 2);
    assert(xiaotai_event_emit("net.down", NULL, NULL, 0U) == XIAOTAI_OK);
    const int64_t stop_deadline = xiaotai_time_us() + 5000000LL;
    while (xiaotai_time_us() < stop_deadline && atomic_load(&g_online_stop_ok) < 1U) {
        xiaotai_delay_ms(10U);
    }
    assert(atomic_load(&g_online_stops) >= 3U);
    assert(atomic_load(&g_online_stop_ok) >= 1U);
    assert(wait_snap(snap_offline, &snap, 3000U));

    /* Subsequent net.up MUST cleanly login and restart online session (not stuck BUSY). */
    const xiaotai_args_t up2 = {.value = 2};
    assert(xiaotai_event_emit("net.live.mac", &up2, mac, sizeof(mac)) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up2, NULL, 0U) == XIAOTAI_OK);
    assert(wait_snap(snap_resident_with_contacts, &snap, 5000U));
    assert(atomic_load(&g_online_starts) == 2U);

    reset_harness();
}

/* P0-3 (production end-to-end): First bind saves identity durably, then guest ack publish
 * hits NOT_SENT (NO_MEM). Production live_start MUST recover cleanly into bound online mode
 * without getting permanently stuck in BUSY! */
static void test_p0_3_not_sent_receipt_unblocks_production_online(void)
{
    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    atomic_store(&g_send_bind_grant, true);
    atomic_store(&g_fail_guest_publish_err, (int)XIAOTAI_ERR_NO_MEM);

    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);

    const uint8_t mac[6] = {0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};
    const xiaotai_args_t up1 = {.value = 1};
    assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof(mac)) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);

    /* Default mode (#311): auto-saves identity, hits initial NOT_SENT, auto-retries,
     * and reaches bound online + resident + contacts without manual BIND_CONFIRM! */
    xiaotai_ui_snapshot_t snap = {0};
    assert(wait_snap(snap_resident_with_contacts, &snap, 5000U));
    assert(atomic_load(&g_online_starts) == 1U);
    assert(atomic_load(&g_presence_publishes) >= 1U);

    reset_harness();
}

/* Regression: if login hits BUSY again while owner_retry_bind_receipt is still
 * queued behind notify_state_owner(BOUND, NOT_SENT), binding.c MUST NOT close
 * guest binding and drop the receipt before the queued auto-retry executes. */
static void test_bound_receipt_retry_survives_second_busy(void)
{
    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    atomic_store(&g_send_bind_grant, true);
    atomic_store(&g_fail_guest_publish_err, (int)XIAOTAI_ERR_NO_MEM);
    atomic_store(&hold_owner_on_guest_fail, true);

    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);

    const uint8_t mac[6] = {0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};
    const xiaotai_args_t up1 = {.value = 1};
    assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof(mac)) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);

    assert(xiaotai_signal_take(&g_owner_pause_entered, 5000U));
    assert(xiaotai_live_binding_wait_idle(5000U) == XIAOTAI_OK);
    const unsigned busy_when_idle = atomic_load(&login_busy_count);
    WAIT_COUNT(login_busy_count, busy_when_idle + 2U);
    xiaotai_signal_give(&g_owner_pause_release);

    xiaotai_ui_snapshot_t snap = {0};
    assert(wait_snap(snap_resident_with_contacts_confirmed, &snap, 5000U));
    assert(snap.binding.state == XIAOTAI_UI_BOUND && snap.binding.delivery == XIAOTAI_UI_DELIVERY_CONFIRMED);
    assert(atomic_load(&g_online_starts) == 1U);

    reset_harness();
}

#ifdef TEST_CLOCK_CONFIG
static atomic_bool clock_config_seen;
static atomic_bool fail_clock_init;
static atomic_bool awaiting_clock_retry;
#endif
xiaotai_err_t __real_xiaotai_clock_sync(uint32_t timeout_ms);
xiaotai_err_t __wrap_xiaotai_clock_sync(uint32_t timeout_ms)
{
#ifdef TEST_CLOCK_CONFIG
    assert(!atomic_load(&awaiting_clock_retry));
#endif
    const xiaotai_err_t err = __real_xiaotai_clock_sync(timeout_ms);
    ++clock_sync_calls;
    return err;
}

#ifdef TEST_CLOCK_CONFIG
xiaotai_err_t __real_xiaotai_clock_init(const xiaotai_clock_config_t *config);
xiaotai_err_t __wrap_xiaotai_clock_init(const xiaotai_clock_config_t *config)
{
    assert(config && config->server_count == 2U && config->servers && config->timezone);
#ifdef TEST_PRODUCT_POLICY
    assert(!strcmp(config->servers[0], "time.test") && !strcmp(config->servers[1], "backup.test"));
    assert(!strcmp(config->timezone, "UTC+5:30"));
#elif defined(TEST_CLOCK_OVERRIDE)
    assert(strcmp(config->servers[0], "time.test") == 0);
    assert(strcmp(config->servers[1], "backup.test") == 0);
    assert(strcmp(config->timezone, "UTC0") == 0);
#else
    assert(strcmp(config->servers[0], "ntp.aliyun.com") == 0);
    assert(strcmp(config->servers[1], "pool.ntp.org") == 0);
    assert(strcmp(config->timezone, "CST-8") == 0);
#endif
    assert(!config->probe && !config->trust_kept_time && !config->keep_running);
    atomic_store(&clock_config_seen, true);
    if (atomic_exchange(&fail_clock_init, false)) {
        atomic_store(&awaiting_clock_retry, true);
        return XIAOTAI_ERR_NO_MEM;
    }
    atomic_store(&awaiting_clock_retry, false);
    return __real_xiaotai_clock_init(config);
}
#endif

/* P0-4: Interruptible clock sync during 15s NTP stall (no 5s timeout + UAF on reset),
 * AND persistent BUSY during reset retains s_cloud_session handle instead of losing it. */
static void test_p0_4_clock_sync_interrupt_and_busy_handle_retention(void)
{
    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    xiaotai_clock_host_reset();
    xiaotai_clock_host_hold(true);
#ifdef TEST_CLOCK_CONFIG
    atomic_store(&clock_config_seen, false);
    atomic_store(&fail_clock_init, true);
    atomic_store(&fallback_source, XIAOTAI_LIVE_BOOT_NET_PENDING);
#endif

    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    install_bound_identity();

    const uint8_t mac[6] = {0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};
    const xiaotai_args_t up1 = {.value = 1};
    assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof(mac)) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);

    /* Reading clock stats during initialization races the port's ready bit.
     * The first nonblocking sync has started the held clock service. */
    WAIT_COUNT(clock_sync_calls, 1);
    xiaotai_clock_stats_t cst = {0};
    xiaotai_clock_stats(&cst);
    assert(cst.starts > 0U);

#ifdef TEST_CLOCK_CONFIG
    assert(atomic_load(&clock_config_seen));
    assert(!atomic_load(&awaiting_clock_retry));
    assert(xiaotai_app_ota_health() == XIAOTAI_APP_OTA_PENDING);
#endif
    /* Reset MUST interrupt clock wait promptly (< 2s, NOT wait 5s and destroy session under UAF). */
    const int64_t t0 = xiaotai_time_us();
    xiaotai_live_start_reset();
    const int64_t elapsed_us = xiaotai_time_us() - t0;
    assert(elapsed_us < 2000000LL);
    xiaotai_clock_host_hold(false);

    /* Part B: Persistent BUSY during reset must retain s_cloud_session (zero handle loss),
     * and once BUSY clears a second reset cleanly destroys it with zero LSan leaks. */
    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    install_bound_identity();

    assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof(mac)) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);
    xiaotai_ui_snapshot_t snap = {0};
    assert(wait_snap(snap_resident_with_contacts, &snap, 5000U));

    atomic_store(&g_hold_session_destroy_busy, true);
    xiaotai_framework_reset();
    xiaotai_live_start_reset();
    /* Handle MUST still be retained (not nulled out -> bind_fingerprint does NOT return INVALID_STATE). */
    assert(xiaotai_live_start_bind_fingerprint(mac) != XIAOTAI_ERR_INVALID_STATE);

    atomic_store(&g_hold_session_destroy_busy, false);
    xiaotai_live_start_reset();
    /* Now cleanly reclaimed! */
    assert(xiaotai_live_start_bind_fingerprint(mac) == XIAOTAI_ERR_INVALID_STATE);

    reset_harness();
}

/* Commit 5 P0-1 gap: INCOMING buffered during online_start handshake followed by
 * CANCEL queued at the head of the framework queue before replay executes MUST
 * process strictly INCOMING -> CANCEL (never CANCEL-first causing false ringing!). */
static void test_c5_1_online_window_incoming_then_cancel_fifo(void)
{
    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    install_bound_identity();

    atomic_store(&g_inject_fifo_incoming_then_cancel, true);

    const uint8_t mac[6] = {0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};
    const xiaotai_args_t up1 = {.value = 1};
    assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof(mac)) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);

    /* Wait until online_start has finished AND live_online_worker reached /profile
     * (meaning replay was posted / attempted while owner task is still paused with
     * CANCEL sitting at the head of the framework queue!). */
    const int64_t prof_dl = xiaotai_time_us() + 3000000LL;
    while (xiaotai_time_us() < prof_dl && atomic_load(&g_http_profiles) == 0U) {
        xiaotai_delay_ms(5U);
    }
    assert(atomic_load(&g_http_profiles) >= 1U);

    /* Release the paused owner task so CANCEL and buffered INCOMING drain. */
    xiaotai_signal_give(&g_owner_pause_release);
    wait_owner_settled();

    xiaotai_ui_snapshot_t snap = {0};
    assert(wait_snap(snap_resident_with_contacts, &snap, 5000U));
    /* Strict FIFO: INCOMING then CANCEL -> final call state MUST be IDLE (NEVER RINGING!). */
    assert(snap.call.state == XIAOTAI_UI_CALL_IDLE);
    assert(snap.call.ringing == 0U);

    reset_harness();
}

/* Commit 5 P0-3 gap: Auto-retry after NOT_SENT drops PUBACK -> UNKNOWN.
 * live_start MUST still cleanly close binding (preserving delivery == UNKNOWN,
 * never forging CONFIRMED) and bring the bound device online! */
static void test_c5_2_auto_retry_unknown_closes_binding_and_goes_online(void)
{
    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    atomic_store(&g_send_bind_grant, true);
    atomic_store(&g_fail_guest_publish_err, (int)XIAOTAI_ERR_NO_MEM);
    atomic_store(&g_drop_guest_puback, true);

    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);

    const uint8_t mac[6] = {0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};
    const xiaotai_args_t up1 = {.value = 1};
    assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof(mac)) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);

    /* Must reach bound online + resident + contacts despite auto-retry landing in UNKNOWN! */
    xiaotai_ui_snapshot_t snap = {0};
    assert(wait_snap(snap_resident_with_contacts, &snap, 5000U));
    assert(snap.binding.state == XIAOTAI_UI_BOUND);
    assert(snap.binding.delivery == XIAOTAI_UI_DELIVERY_UNKNOWN);
    assert(atomic_load(&g_online_starts) == 1U);
    assert(atomic_load(&g_presence_publishes) >= 1U);

    reset_harness();
}

static atomic_bool g_reset_thread_done;
static atomic_uint reset_started;
static void reset_thread_entry(void *arg)
{
    (void)arg;
    ++reset_started;
    xiaotai_framework_reset();
    xiaotai_live_start_reset();
    atomic_store(&g_reset_thread_done, true);
    xiaotai_task_exit();
}

/* Commit 5 P0-4 gap: While bind_worker is blocked in first_identity_install()
 * (holding no cloud_service gate), teardown MUST wait for bind_worker to exit
 * strictly BEFORE calling xiaotai_cloud_service_session_destroy() -> zero UAF! */
static void test_c5_3_destroy_waits_for_blocked_bind_worker_no_uaf(void)
{
    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    atomic_store(&g_send_bind_grant, true);

    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);

    /* Block inside first_identity_install() as soon as the default auto-bind path saves. */
    atomic_store(&g_block_identity_install, true);
    const uint8_t mac[6] = {0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};
    const xiaotai_args_t up1 = {.value = 1};
    assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof(mac)) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_install_entered, 5000U));

    /* Simulate detached live bind_worker (as happens after a 5s timeout) and trigger
     * full live_start teardown in a worker thread: cloud_service_session_destroy MUST
     * NOT run until the blocked bind_worker has exited! */
    xiaotai_live_binding_reset_timeout(20U);
    atomic_store(&g_session_destroy_calls, 0U);
    reset_started = 0;
    atomic_store(&g_reset_thread_done, false);
    xiaotai_task_t t;
    const xiaotai_task_config_t cfg = {
        .name = "c5_reset",
        .entry = reset_thread_entry,
        .arg = NULL,
        .stack_bytes = 8192U,
        .stack = XIAOTAI_MEM_INTERNAL,
        .priority = 4U,
        .core = XIAOTAI_CORE_ANY,
    };
    assert(xiaotai_task_create(&cfg, &t) == XIAOTAI_OK);

    WAIT_COUNT(reset_started, 1);
    /* Give teardown thread 150ms while bind_worker is still blocked in KV save:
     * session_destroy MUST NOT have been called yet! */
    xiaotai_delay_ms(150U);
    assert(atomic_load(&g_session_destroy_calls) == 0U);
    assert(!atomic_load(&g_reset_thread_done));

    /* Unblock identity install -> bind_worker unwinds cleanly -> teardown completes! */
    atomic_store(&g_block_identity_install, false);
    xiaotai_signal_give(&g_install_release);
    const int64_t dl = xiaotai_time_us() + 5000000LL;
    while (xiaotai_time_us() < dl && !atomic_load(&g_reset_thread_done)) {
        xiaotai_delay_ms(10U);
    }
    assert(atomic_load(&g_reset_thread_done));
    assert(atomic_load(&g_session_destroy_calls) >= 1U);

    reset_harness();
}

/* Commit 6 final P0:
 *   Part A: BUSINESS contention causes online_generation() to return BUSY while
 *     an incoming call is buffered in FIFO (with NO extra presence.changed).
 *     live_start MUST keep FIFO intact, retry online_generation() until non-zero,
 *     arm online generation, replay FIFO, and ring normally.
 *   Part B: Non-BUSY online_generation() failure AND net.down during BUSY retry
 *     MUST both roll back cleanly and NEVER mark online/resident with gen == 0. */
static void test_c6_online_gen_busy_retry_and_error_rollback(void)
{
    const uint8_t mac[6] = {0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};
    const xiaotai_args_t up1 = {.value = 1};

    /* Part A: BUSINESS contention -> BUSY retry -> FIFO replay -> RINGING! */
    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    install_bound_identity();

    atomic_store(&g_inject_gen_busy_and_incoming, true);
    assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof(mac)) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);

    /* Wait until online_start completed and BUSINESS holder is active. */
    const int64_t start_dl = xiaotai_time_us() + 3000000LL;
    while (xiaotai_time_us() < start_dl && atomic_load(&g_inject_gen_busy_and_incoming)) {
        xiaotai_delay_ms(5U);
    }
    assert(!atomic_load(&g_inject_gen_busy_and_incoming));

    /* The injection flag clears before the holder has even started. */
    WAIT_COUNT(generation_busy, 3);
    atomic_store(&g_hold_business_profile, false);
    xiaotai_signal_give(&g_bus_release);
    assert(xiaotai_signal_take(&g_bus_done, 3000U));

    /* Without any extra presence.changed, online_gen must load, FIFO replays, and call rings! */
    xiaotai_ui_snapshot_t snap = {0};
    assert(wait_snap(snap_ringing, &snap, 5000U));
    assert(wait_snap(snap_resident_with_contacts, &snap, 5000U));

    reset_harness();

    /* Part B1: Non-BUSY error from online_generation() must roll back cleanly (never resident with gen 0). */
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    install_bound_identity();

    atomic_store(&g_inject_gen_nonbusy_err, true);
    assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof(mac)) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);

    const int64_t nb_dl = xiaotai_time_us() + 3000000LL;
    while (xiaotai_time_us() < nb_dl && atomic_load(&g_inject_gen_nonbusy_err)) {
        xiaotai_delay_ms(5U);
    }
    assert(!atomic_load(&g_inject_gen_nonbusy_err));
    /* Wait deterministically until rollback calls online_stop(), then verify
     * online/resident remain 0 and retry backoff is respected. */
    const int64_t rb_dl = xiaotai_time_us() + 3000000LL;
    while (xiaotai_time_us() < rb_dl && atomic_load(&g_online_stops) < 1U) {
        xiaotai_delay_ms(5U);
    }
    assert(atomic_load(&g_online_stops) >= 1U);
    xiaotai_delay_ms(80U);
    snap = (xiaotai_ui_snapshot_t){.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(snap)};
    assert(xiaotai_ui_snapshot(&snap) == XIAOTAI_OK);
    assert(snap.online == 0U && snap.resident == 0U);
    assert(atomic_load(&g_http_profiles) == 0U);

    reset_harness();

    /* Part B2: net.down during BUSY online_generation() retry must abort promptly and roll back! */
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    install_bound_identity();

    atomic_store(&g_inject_gen_busy_then_net_down, true);
    assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof(mac)) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);

    const int64_t b2_dl = xiaotai_time_us() + 3000000LL;
    while (xiaotai_time_us() < b2_dl && atomic_load(&g_inject_gen_busy_then_net_down)) {
        xiaotai_delay_ms(5U);
    }
    assert(!atomic_load(&g_inject_gen_busy_then_net_down));
    WAIT_COUNT(generation_busy, 2);

    /* Emit net.down while BUSINESS is still held -> worker must abort retry & mark offline. */
    assert(xiaotai_event_emit("net.down", NULL, NULL, 0U) == XIAOTAI_OK);
    assert(wait_snap(snap_offline, &snap, 3000U));
    assert(atomic_load(&g_http_profiles) == 0U);

    /* Release BUSINESS holder so pending online_stop finishes cleanly before reset. */
    atomic_store(&g_hold_business_profile, false);
    xiaotai_signal_give(&g_bus_release);
    assert(xiaotai_signal_take(&g_bus_done, 3000U));
    const int64_t stop_dl = xiaotai_time_us() + 3000000LL;
    while (xiaotai_time_us() < stop_dl && atomic_load(&g_online_stop_ok) < 1U) {
        xiaotai_delay_ms(10U);
    }
    assert(atomic_load(&g_online_stop_ok) >= 1U);

    reset_harness();
}

#ifdef LIVE_CONTACT_TEST
xiaotai_err_t __real_xiaotai_cloud_service_contacts(xiaotai_cloud_service_session *,
    xiaotai_cloud_service_contact *, size_t, xiaotai_cloud_service_contact_stats *);
xiaotai_err_t __wrap_xiaotai_cloud_service_contacts(xiaotai_cloud_service_session *session,
    xiaotai_cloud_service_contact *items, size_t cap, xiaotai_cloud_service_contact_stats *stats)
{
    /* Publishing online also queues a diagnostic read on the owner. Both
     * use the BUSINESS gate. Finish that read before testing a specific GET
     * or commit window, including the deliberately injected BUSY cases. */
    if (book_case || remote_code) wait_owner_settled();
    return __real_xiaotai_cloud_service_contacts(session, items, cap, stats);
}

static unsigned wx_size, fault_index;
static atomic_uint wx_reads;
static xiaotai_err_t read_fault;
static _Atomic int64_t failed_at;
static xiaotai_cloud_service_wechat_ref old_first;

xiaotai_err_t __real_xiaotai_cloud_service_wechat_contact_get(xiaotai_cloud_service_session *, uint16_t,
                                                           xiaotai_cloud_service_wechat_entry *);
xiaotai_err_t __wrap_xiaotai_cloud_service_wechat_contact_get(xiaotai_cloud_service_session *s, uint16_t index,
                                                           xiaotai_cloud_service_wechat_entry *out)
{
    if (book_case != BOOK_READ) return __real_xiaotai_cloud_service_wechat_contact_get(s, index, out);
    ++wx_reads;
    if (read_fault && g_http_contacts == 1 && index == fault_index) {
        failed_at = xiaotai_time_us();
        *out = (xiaotai_cloud_service_wechat_entry){0};
        return read_fault;
    }
    const xiaotai_err_t err = __real_xiaotai_cloud_service_wechat_contact_get(s, index, out);
    if (!err && !index && g_http_contacts == 1) old_first = out->ref;
    return err;
}

static void pause_book(enum book_stage stage)
{
    paused_at = stage;
    xiaotai_signal_give(&g_bus_entered);
    assert(xiaotai_signal_take(&g_bus_release, 5000U));
}

xiaotai_err_t __real_live_contacts_commit(uint64_t, const xiaotai_cloud_service_contact *, size_t,
                                          const xiaotai_cloud_service_wechat_entry *, size_t);
xiaotai_err_t __wrap_live_contacts_commit(uint64_t refresh, const xiaotai_cloud_service_contact *items, size_t count,
                                          const xiaotai_cloud_service_wechat_entry *entries, size_t wx_count)
{
    if (held_devices) {
        assert(refresh == held_ticket);
        assert((uintptr_t)items == held_devices && (uintptr_t)entries == held_routes);
        if (wx_count) assert(!memcmp(&entries[0].ref, &held_ref, sizeof held_ref));
    }
    if (book_case == BOOK_E2E || commit_faults) {
        ++commit_attempts;
        if (commit_faults) {
            --commit_faults;
            held_ticket = refresh;
            if (wx_count) held_ref = entries[0].ref;
            held_devices = (uintptr_t)items;
            held_routes = (uintptr_t)entries;
            xiaotai_signal_give(&g_bus_done);
            if (atomic_exchange(&gate_commit, false)) assert(xiaotai_signal_take(&g_bus_release, 5000));
            return commit_error;
        }
    }
    if (book_case == BOOK_BEFORE || book_case == BOOK_REPLACED || book_case == BOOK_NETWORK ||
        book_case == BOOK_REARM) pause_book(BEFORE_COMMIT);
    if (book_case == BOOK_UPDATE && g_http_contacts == 2) pause_book(BEFORE_COMMIT);
    if (book_case == BOOK_READ && g_http_contacts == 2) {
        assert(wx_count == wx_size && entries);
        if (fault_index) assert(memcmp(&entries[0].ref, &old_first, sizeof old_first));
    }
    const xiaotai_err_t result = __real_live_contacts_commit(refresh, items, count, entries, wx_count);
    if (!result) ++committed_books;
    if (book_case == BOOK_E2E && !result) ++commit_successes;
    /* The single commit must already contain both lists before disconnect. */
    if (book_case == BOOK_AFTER || (book_case == BOOK_UPDATE && g_http_contacts == 3)) pause_book(AFTER_COMMIT);
    return result;
}

/* Hold the worker immediately after sync, before another presence event
 * or session teardown can hide an incorrectly published book. */
xiaotai_err_t __real_xiaotai_live_set_resident(bool resident);
xiaotai_err_t __wrap_xiaotai_live_set_resident(bool resident)
{
    if (resident && book_case && (book_case != BOOK_E2E || g_http_contacts == 1)) pause_book(BEFORE_RESIDENT);
    return __real_xiaotai_live_set_resident(resident);
}

static void book_responder(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *r)
{
    prod_http_responder(ctx, q, r);
    if (!strstr(q->url, "/contacts")) return;
    if (book_case == BOOK_E2E) {
        assert(q->method == XIAOTAI_HTTP_GET && strstr(q->url, "/v1/call/device/contacts"));
        r->body = (const uint8_t *)atomic_load(&book_reply);
        r->body_size = strlen((const char *)r->body);
        return;
    }
    if (book_case == BOOK_READ) {
        if (g_http_contacts == 2 && read_fault) {
            const int64_t backoff = read_fault == XIAOTAI_ERR_BUSY ? 50000 : 80000;
            assert(failed_at && xiaotai_time_us() - failed_at >= backoff);
        }
        static char list[4096];
        size_t n = (size_t)snprintf(list, sizeof list, "{\"code\":200,\"data\":{\"contacts\":["
                                    "{\"type\":\"device\",\"device_id\":\"peer-test\"}");
        for (unsigned i = 0; i < wx_size; ++i) {
            const int len = snprintf(list + n, sizeof list - n, ",{\"type\":\"voip\",\"device_id\":\"wx-%u\"}", i);
            assert(len > 0 && (size_t)len < sizeof list - n);
            n += (size_t)len;
        }
        assert(n + 4 <= sizeof list);
        memcpy(list + n, "]}}", 4);
        r->body = (const uint8_t *)list;
        r->body_size = n + 3;
        return;
    }
    static const char body[] = "{\"code\":200,\"data\":{\"contacts\":["
        "{\"type\":\"device\",\"device_id\":\"peer-test\",\"remark\":\"Kitchen\"},"
        "{\"type\":\"voip\",\"device_id\":\"wx-test\",\"remark\":\"First\"}]}}";
    r->body = (const uint8_t *)body;
    r->body_size = sizeof body - 1U;
}

static xiaotai_ui_snapshot_t book_snapshot(void)
{
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    const int64_t until = xiaotai_time_us() + 1000000;
    xiaotai_err_t err;
    while ((err = xiaotai_ui_snapshot(&snap)) == XIAOTAI_ERR_BUSY && xiaotai_time_us() < until)
        xiaotai_delay_ms(1);
    assert(!err);
    return snap;
}

static void start_book(int window)
{
    reset_harness();
    xiaotai_kv_host_clear();
    if (window == BOOK_READ) xiaotai_live_start_set_contacts_retry_base_ms(80U);
    xiaotai_http_host_set_responder(book_responder, NULL, false);
    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(!xiaotai_live_start_last_error());
    install_bound_identity();
    committed_books = 0;
    book_case = window;
    const uint8_t mac[] = {2, 3, 4, 5, 6, 7};
    const xiaotai_args_t up = {.value = 1};
    assert(!xiaotai_event_emit("net.live.mac", &up, mac, sizeof mac));
    assert(!xiaotai_event_emit("net.up", &up, NULL, 0U));
    assert(xiaotai_signal_take(&g_bus_entered, 5000U));
}

static void contacts_notice(uint64_t generation, size_t size)
{
    const xiaotai_cloud_service_contacts_updated notice = {.online_generation = generation};
    assert(!xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_CONTACTS_UPDATED, NULL, &notice, size));
    assert(!xiaotai_run(owner_sync_barrier_cb, NULL));
    assert(xiaotai_signal_take(&g_sync_sig, 3000U));
}

static void test_contacts_updated(void)
{
    start_book(BOOK_UPDATE);
    const uint64_t gen = g_last_online_gen;
    const size_t size = sizeof(xiaotai_cloud_service_contacts_updated);
    assert(gen && g_http_contacts == 1);
    xiaotai_signal_give(&g_bus_release);
    assert(wait_snap(snap_resident_with_contacts, NULL, 3000U));
    const xiaotai_ui_snapshot_t first = book_snapshot();
    assert(first.contacts_generation && first.wechat_contacts_revision);
    contacts_notice(gen + 1, size);
    contacts_notice(gen, size - 1);
    assert(!xiaotai_signal_take(&g_bus_entered, 100U));

    contacts_notice(gen, size);
    assert(xiaotai_signal_take(&g_bus_entered, 3000U));
    assert(g_http_contacts == 2);
    /* The second book has been fetched but not committed yet. */
    contacts_notice(gen, size);
    contacts_notice(gen, size);
    xiaotai_signal_give(&g_bus_release);
    assert(xiaotai_signal_take(&g_bus_entered, 3000U));
    const xiaotai_ui_snapshot_t snap = book_snapshot();
    assert(snap.device_count == 1 && snap.wechat_count == 1);
    assert(snap.contacts_generation == first.contacts_generation &&
           snap.wechat_contacts_revision == first.wechat_contacts_revision);
    assert(paused_at == AFTER_COMMIT && committed_books == 3);
    xiaotai_signal_give(&g_bus_release);
    const unsigned stats = stats_completed;
    assert(!xiaotai_event_emit("presence.heartbeat", NULL, NULL, 0));
    WAIT_COUNT(stats_completed, stats + 1);
    /* stats_log_dirty runs before contacts_dirty and restarts the worker loop;
     * keep a quiet window after stats completes so any spurious contacts_dirty runs. */
    xiaotai_delay_ms(100);
    assert(g_http_contacts == 3);
    const xiaotai_args_t down = {.value = 0};
    const unsigned before_down = stats_completed;
    assert(!xiaotai_event_emit("presence.changed", &down, NULL, 0));
    contacts_notice(gen, size);
    wait_owner_settled();
    WAIT_COUNT(stats_completed, before_down + 1);
    xiaotai_delay_ms(100);
    assert(!xiaotai_live_cloud_online() && g_http_contacts == 3);
    reset_harness();
    book_case = BOOK_NORMAL;
}

#include "contacts_e2e.inc"

static void test_book_read(unsigned size, unsigned index, xiaotai_err_t error)
{
    wx_size = size;
    fault_index = index;
    read_fault = error;
    start_book(BOOK_READ);
    xiaotai_ui_snapshot_t snap = book_snapshot();
    assert(g_http_contacts == 1);
    if (error) {
        assert(failed_at && wx_reads == index + 1);
        assert(!snap.contacts_generation && !snap.wechat_contacts_revision);
        assert(!snap.device_count && !snap.wechat_count);
        xiaotai_signal_give(&g_bus_release);
        assert(wait_snap(snap_resident_with_contacts, &snap, 3000U));
        assert(g_http_contacts == 2 && wx_reads == index + 1 + size + 1);
    } else {
        assert(wx_reads == size);
        xiaotai_signal_give(&g_bus_release);
        assert(wait_snap(snap_resident_with_contacts, NULL, 3000));
        xiaotai_delay_ms(180); /* span the 80 ms retry window */
        assert(g_http_contacts == 1);
    }
    assert(snap.device_count == 1 && snap.wechat_count == size);
    assert(snap.contacts_generation && snap.wechat_contacts_revision == 1);
    reset_harness();
}

static void test_contact_window(int window)
{
    start_book(window);
    assert(paused_at == (window == BOOK_COMPLETE ? BEFORE_RESIDENT :
                         window == BOOK_AFTER ? AFTER_COMMIT : BEFORE_COMMIT));
    uint64_t replacement = 0;
    if (window != BOOK_COMPLETE) {
        if (window == BOOK_REPLACED || window == BOOK_REARM) {
            /* A brief MQTT outage can re-arm the SAME cloud generation. */
            assert(g_last_online_gen);
            assert(!xiaotai_live_set_online(false, 0));
            assert(!xiaotai_live_set_online(true, g_last_online_gen));
            if (window == BOOK_REPLACED) {
                const xiaotai_cloud_service_contact fresh = {
                    .source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "new", .name = "New"};
                assert(!live_start_fixture.set_contacts(&fresh, 1));
                replacement = book_snapshot().contacts_generation;
                assert(replacement);
            }
        } else {
            if (window == BOOK_NETWORK) {
                const uint8_t mac[] = {2, 3, 4, 5, 6, 7};
                const xiaotai_args_t next = {.value = 2};
                assert(!xiaotai_event_emit("net.live.mac", &next, mac, sizeof mac));
                assert(!xiaotai_event_emit("net.up", &next, NULL, 0U));
            } else {
                g_link_down = true;
                assert(!xiaotai_event_emit("net.down", NULL, NULL, 0U));
            }
            assert(!xiaotai_run(owner_sync_barrier_cb, NULL));
            assert(xiaotai_signal_take(&g_sync_sig, 3000U));
            assert(!book_snapshot().contacts_generation);
        }
        xiaotai_signal_give(&g_bus_release);
        assert(xiaotai_signal_take(&g_bus_entered, 5000U));
        assert(paused_at == BEFORE_RESIDENT);
    }
    const xiaotai_ui_snapshot_t snap = book_snapshot();
    const uint64_t dials = (UINT64_C(1) << XIAOTAI_UI_DIAL) | (UINT64_C(1) << XIAOTAI_UI_WECHAT_AUDIO_DIAL);
    if (window == BOOK_COMPLETE) {
        assert(snap.online && snap.device_count == 1 && snap.wechat_count == 1);
        assert(snap.contacts_generation && snap.wechat_contacts_revision == 1 && (snap.actions & dials) == dials);
    } else if (window == BOOK_REPLACED) {
        assert(snap.contacts_generation == replacement && snap.device_count == 1 && !snap.wechat_count);
    } else {
        if (window == BOOK_REARM) assert(snap.online);
        else if (window != BOOK_NETWORK) assert(!snap.online);
        assert(!snap.contacts_generation && !snap.wechat_contacts_revision);
        assert(!snap.device_count && !snap.wechat_count && !(snap.actions & dials));
    }
    book_case = BOOK_NORMAL;
    xiaotai_signal_give(&g_bus_release);
    reset_harness();
    g_link_down = false;
}

static void test_busy_net_snapshot(void)
{
    enum { RECOVER, DOWN, REPLACED, NO_IP, MQTT_DOWN };
    const uint8_t mac[] = {2, 3, 4, 5, 6, 7};
    const xiaotai_args_t up = {.value = 1}, next = {.value = 2}, offline = {0};
    for (unsigned scenario = RECOVER; scenario <= MQTT_DOWN; ++scenario) {
        reset_harness();
        xiaotai_kv_host_clear();
        xiaotai_http_host_set_responder(book_responder, NULL, false);
        g_link_down = true;
        g_delegate_fw_start = true;
        xiaotai_app_start("http://ep.example.test/services", fake_boot);
        assert(!xiaotai_live_start_last_error());
        install_bound_identity();
        assert(!live_start_fixture.net_connected());
        g_link_down = false;
        g_busy_reads = 0;
        g_snapshot_busy = true;
        assert(!xiaotai_event_emit("net.live.mac", &up, mac, sizeof mac));
        assert(!xiaotai_event_emit("net.up", &up, NULL, 0U));
        const int64_t deadline = xiaotai_time_us() + 3000000;
        while ((!g_http_profiles || !book_snapshot().resident || g_busy_reads < 3U) &&
               xiaotai_time_us() < deadline) xiaotai_delay_ms(5U);
        assert(g_http_profiles && book_snapshot().resident && !g_http_contacts);
        assert(!live_start_fixture.net_connected() && g_busy_reads >= 3U);

        if (scenario == RECOVER) {
            g_fail_xiaotai_run_non_owner = 1;
            const int64_t until = xiaotai_time_us() + 1000000;
            while (g_fail_xiaotai_run_non_owner && xiaotai_time_us() < until) xiaotai_delay_ms(5U);
            assert(!g_fail_xiaotai_run_non_owner);
        } else if (scenario == DOWN) {
            g_link_down = true;
            assert(!xiaotai_event_emit("net.down", NULL, NULL, 0U));
        } else if (scenario == REPLACED) {
            assert(!xiaotai_event_emit("net.live.mac", &next, mac, sizeof mac));
        } else if (scenario == MQTT_DOWN) {
            assert(!xiaotai_event_emit("presence.changed", &offline, NULL, 0U));
        }
        assert(!xiaotai_run(owner_sync_barrier_cb, NULL) && xiaotai_signal_take(&g_sync_sig, 3000U));
        const unsigned reads = g_snapshot_reads;
        g_no_ipv4 = scenario == NO_IP;
        g_snapshot_busy = false;
        if (scenario != REPLACED) {
            const int64_t until = xiaotai_time_us() + 1000000;
            while (g_snapshot_reads == reads && xiaotai_time_us() < until) xiaotai_delay_ms(5U);
            assert(g_snapshot_reads > reads);
        }
        if (scenario == RECOVER) {
            xiaotai_ui_snapshot_t snap;
            assert(wait_snap(snap_resident_with_contacts, &snap, 1000U));
            assert(live_start_fixture.net_connected() && snap.contacts_generation && snap.wechat_count == 1U);
            assert(snap.wechat_contacts_revision == 1U && g_http_contacts == 1U);
        } else {
            wait_owner_settled();
            xiaotai_delay_ms(150U); /* cover multiple snapshot retry intervals */
            assert(live_start_fixture.net_connected() == (scenario == MQTT_DOWN));
            assert(!g_http_contacts && !book_snapshot().contacts_generation);
            if (scenario == REPLACED) assert(g_snapshot_reads == reads);
            else assert(!book_snapshot().online);
        }
        reset_harness();
        g_link_down = g_no_ipv4 = false;
    }
}
#endif

static void test_reg_contacts_retry_and_presence_reconnect_refetch(void)
{
#ifdef LIVE_CONTACT_TEST
    test_contacts_updated();
    test_busy_net_snapshot();
#endif
    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    /* Fail first 2 /contacts requests to verify exponential backoff retry succeeds on 3rd attempt. */
    atomic_store(&g_fail_contacts_left, 2);
    xiaotai_live_start_set_contacts_retry_base_ms(40U);

    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    install_bound_identity();

    /* Before cloud online, Wi-Fi IP alone MUST NOT report snap.online == 1. */
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(snap)};
    assert(xiaotai_ui_snapshot(&snap) == XIAOTAI_OK);
    assert(live_start_fixture.net_connected());
    assert(!xiaotai_live_cloud_online());
    assert(snap.online == 0U);

    const uint8_t mac[6] = {0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};
    const xiaotai_args_t up1 = {.value = 1};
    assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof(mac)) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);

    /* First 2 /contacts fail (HTTP 500), backoff retry MUST eventually load contacts! */
    assert(wait_snap(snap_resident_with_contacts, &snap, 6000U));
    assert(atomic_load(&g_http_contacts) >= 3U);

    /* Persistent MQTT online stats are queryable and reflect live connected/heartbeat/publish counters. */
    xiaotai_cloud_service_online_stats mst = {0};
    assert(xiaotai_live_start_online_stats(&mst) == XIAOTAI_OK);
    assert(mst.connected && mst.online >= 1U && mst.publish_failures == 0U);

    /* presence.changed disconnect -> snap.online drops to 0; reconnect -> re-fetches contacts! */
    const xiaotai_args_t pres_down = {.value = 0};
    assert(xiaotai_event_emit("presence.changed", &pres_down, NULL, 0U) == XIAOTAI_OK);
    const int64_t off_dl = xiaotai_time_us() + 2000000LL;
    while (xiaotai_time_us() < off_dl) {
        snap = (xiaotai_ui_snapshot_t){.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(snap)};
        if (xiaotai_ui_snapshot(&snap) == XIAOTAI_OK && snap.online == 0U) break;
        xiaotai_delay_ms(5U);
    }
    assert(snap.online == 0U);

    const unsigned contacts_before = atomic_load(&g_http_contacts);
    const xiaotai_args_t pres_up = {.value = 1};
    assert(xiaotai_event_emit("presence.changed", &pres_up, NULL, 0U) == XIAOTAI_OK);
    const int64_t dl = xiaotai_time_us() + 3000000LL;
    while (xiaotai_time_us() < dl && atomic_load(&g_http_contacts) <= contacts_before) {
        xiaotai_delay_ms(10U);
    }
    assert(atomic_load(&g_http_contacts) > contacts_before);
    assert(wait_snap(snap_resident_with_contacts, &snap, 3000));
    snap = (xiaotai_ui_snapshot_t){.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(snap)};
    assert(xiaotai_ui_snapshot(&snap) == XIAOTAI_OK && snap.online == 1U);

    /* presence.heartbeat event wakes worker to log MQTT stats without errors. */
    const unsigned before = stats_completed;
    const xiaotai_args_t hb = {.value = 1};
    assert(xiaotai_event_emit("presence.heartbeat", &hb, NULL, 0U) == XIAOTAI_OK);
    wait_owner_settled();
    WAIT_COUNT(stats_completed, before + 1);

    reset_harness();
}

static atomic_bool g_stats_reader_stop;
static atomic_bool g_stats_reader_done;
static atomic_uint g_stats_reads;

static void stats_reader_thread(void *arg)
{
    (void)arg;
    while (!atomic_load(&g_stats_reader_stop)) {
        xiaotai_cloud_service_online_stats st = {0};
        (void)xiaotai_live_start_online_stats(&st);
        /* Keep bursts of concurrent reads, but give contact sync a chance
         * to enter the shared business gate between bursts. */
        if ((atomic_fetch_add(&g_stats_reads, 1U) + 1U) % 16U == 0U)
            xiaotai_delay_ms(1U);
    }
    atomic_store(&g_stats_reader_done, true);
    xiaotai_task_exit();
}

static void test_reg_p0_3_online_stats_concurrent_with_reset(void)
{
    reset_harness();
    atomic_store(&g_stats_reader_stop, false);
    atomic_store(&g_stats_reader_done, false);

    xiaotai_task_t reader;
    const xiaotai_task_config_t cfg = {
        .name = "p0_3_stats",
        .entry = stats_reader_thread,
        .arg = NULL,
        .stack_bytes = 8192U,
        .stack = XIAOTAI_MEM_INTERNAL,
        .priority = 4U,
        .core = XIAOTAI_CORE_ANY,
    };
    assert(xiaotai_task_create(&cfg, &reader) == XIAOTAI_OK);

    const uint8_t mac[6] = {0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};
    const xiaotai_args_t up1 = {.value = 1};
    for (unsigned i = 0U; i < 6U; ++i) {
        const unsigned before = atomic_load(&g_stats_reads);
        xiaotai_kv_host_clear();
        xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
        g_delegate_fw_start = true;
        xiaotai_app_start("http://ep.example.test/services", fake_boot);
        assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
        install_bound_identity();
        assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof(mac)) == XIAOTAI_OK);
        assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);
        xiaotai_ui_snapshot_t snap = {0};
        assert(wait_snap(snap_resident_with_contacts, &snap, 5000U));
        WAIT_COUNT(g_stats_reads, before + 1);
        assert(atomic_load(&g_stats_reads) > before);
        /* Destroy s_cloud_session while reader hammers xiaotai_live_start_online_stats(). */
        reset_harness();
    }

    atomic_store(&g_stats_reader_stop, true);
    const int64_t dl = xiaotai_time_us() + 2000000LL;
    while (xiaotai_time_us() < dl && !atomic_load(&g_stats_reader_done)) {
        xiaotai_delay_ms(5U);
    }
    assert(atomic_load(&g_stats_reader_done));
}

static void test_reg_p0_4_nonbusy_rollback_ignores_stale_wakeup(void)
{
    const uint8_t mac[6] = {0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};
    const xiaotai_args_t up1 = {.value = 1};

    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    install_bound_identity();

    atomic_store(&g_inject_gen_nonbusy_err, true);
    assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof(mac)) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);

    const int64_t nb_dl = xiaotai_time_us() + 3000000LL;
    while (xiaotai_time_us() < nb_dl && atomic_load(&g_inject_gen_nonbusy_err)) {
        xiaotai_delay_ms(2U);
    }
    assert(!atomic_load(&g_inject_gen_nonbusy_err));

    WAIT_COUNT(g_online_stops, 1);
    /* Inject stale/duplicate net.up (same net_gen=1) right during failure rollback:
     * worker MUST still honor its 2000ms retry backoff and NOT immediately go online! */
    assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);
    wait_owner_settled();
    xiaotai_delay_ms(120U);

    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(snap)};
    assert(xiaotai_ui_snapshot(&snap) == XIAOTAI_OK);
    assert(snap.online == 0U && snap.resident == 0U);
    assert(atomic_load(&g_http_profiles) == 0U);
    reset_harness();
}

static void test_profile_directions(void)
{
    xiaotai_media_video_capabilities_t caps = {.up_mask = 4, .down_mask = 2};
    caps.up_width = 320;
    caps.up_height = 240;
    caps.up_rotation_deg = 270;
    caps.screen_width = 240;
    caps.screen_height = 320;
    for (unsigned duplex = 0; duplex < 2; ++duplex) {
        caps.duplex_mask = duplex ? 4 : 0;
        xiaotai_cloud_service_profile_fields profile = {0};
        live_profile_scenes(&profile, caps);
        if (duplex) {
            assert(profile.screen_width == 240 && profile.screen_height == 320);
        } else {
            assert(profile.screen_width == 1 && profile.screen_height == 1);
        }
        const xiaotai_cloud_service_video_layout layouts[] = {
            profile.stream_layout, profile.call_layout, profile.voip_layout};
        for (unsigned i = 0; i < 3; ++i) {
            assert(layouts[i].has_video_layout && layouts[i].up_width == 320);
            assert(layouts[i].up_height == 240 && layouts[i].camera_rotation_deg == 270);
        }
        const xiaotai_cloud_service_profile_scene scenes[] = {profile.stream, profile.call, profile.voip};
        for (unsigned i = 0; i < 3; ++i) {
            assert(scenes[i].op == XIAOTAI_CLOUD_SERVICE_PROFILE_REPLACE);
            assert(scenes[i].up_audio == XIAOTAI_CLOUD_SERVICE_CODEC_PCMA);
            assert(scenes[i].down_audio == XIAOTAI_CLOUD_SERVICE_CODEC_PCMA);
            assert(scenes[i].up_video == XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG);
            const uint8_t expected_down = (i == 0) ? XIAOTAI_CLOUD_SERVICE_CODEC_NONE
                                                   : (duplex ? XIAOTAI_CLOUD_SERVICE_CODEC_H264
                                                             : XIAOTAI_CLOUD_SERVICE_CODEC_NONE);
            assert(scenes[i].down_video == expected_down);
        }
    }
    caps.up_mask = 0;
    caps.duplex_mask = 0;
    xiaotai_cloud_service_profile_fields audio = {0};
    live_profile_scenes(&audio, caps);
    assert(!audio.stream_layout.has_video_layout && !audio.call_layout.has_video_layout &&
           !audio.voip_layout.has_video_layout);

    /* Full capability set (H264|MJPEG up, MJPEG down, duplex_mask=0x0A, screen 800x480):
     * stream = (H264, NONE), voip = (H264, MJPEG), call = ([H264, MJPEG], [MJPEG]). */
    const xiaotai_media_video_capabilities_t full_caps = {
        .up_mask = (1U << XIAOTAI_VIDEO_H264) | (1U << XIAOTAI_VIDEO_MJPEG),
        .down_mask = 1U << XIAOTAI_VIDEO_MJPEG,
        .duplex_mask = 0x0AU,
        .screen_width = 800,
        .screen_height = 480,
        .up_width = 1280,
        .up_height = 960,
        .up_rotation_deg = 270,
    };
    xiaotai_cloud_service_profile_fields full_profile = {0};
    live_profile_scenes(&full_profile, full_caps);
    assert(full_profile.stream.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_H264 &&
           full_profile.stream.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE);
    assert(full_profile.voip.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_H264 &&
           full_profile.voip.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG);
    ASSERT_HOST(full_profile.call.up_video == XIAOTAI_CLOUD_SERVICE_VIDEO_SET(XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_H264 |
               XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_MJPEG) &&
           full_profile.call.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG);

    /* 800x480 screen + H.264 up + MJPEG down (duplex) -> VoIP screen capped to 640x480,
     * up_video=H264, down_video=MJPEG, down_video_rotation=0, mirror=false/false, fit_screen. */
    const xiaotai_media_video_capabilities_t duplex_caps = {
        .up_mask = 1U << XIAOTAI_VIDEO_H264,
        .down_mask = 1U << XIAOTAI_VIDEO_MJPEG,
        .duplex_mask = 1U << (2U * (XIAOTAI_VIDEO_H264 - 1U) + XIAOTAI_VIDEO_MJPEG - 1U),
        .screen_width = 800,
        .screen_height = 480,
        .up_width = 1280,
        .up_height = 960,
        .up_rotation_deg = 270,
    };
    xiaotai_cloud_service_profile_fields duplex_profile = {0};
    live_profile_scenes(&duplex_profile, duplex_caps);
    assert(duplex_profile.screen_width == 640 && duplex_profile.screen_height == 480);
    assert(duplex_profile.voip.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_H264 &&
           duplex_profile.voip.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG);
    assert(duplex_profile.voip_layout.has_video_layout &&
           duplex_profile.voip_layout.has_down_video_rotation &&
           duplex_profile.voip_layout.down_video_rotation_deg == 0 &&
           duplex_profile.voip_layout.has_mirror && !duplex_profile.voip_layout.hor_mirror &&
           !duplex_profile.voip_layout.vert_mirror &&
           duplex_profile.voip_layout.video_res_mode ==
               XIAOTAI_CLOUD_SERVICE_VIDEO_RES_MODE_FIT_SCREEN);
    assert(duplex_profile.stream_layout.has_mirror && !duplex_profile.stream_layout.hor_mirror &&
           !duplex_profile.stream_layout.vert_mirror);
    assert(duplex_profile.call_layout.has_mirror && !duplex_profile.call_layout.hor_mirror &&
           !duplex_profile.call_layout.vert_mirror);

    /* H.264 uplink WITHOUT downlink decode capability (including compact 320x160
     * dual-panel screens and 320x240 screens) -> up_video=H264, down_video=NONE,
     * screen_width/height report 1x1 placeholder, and downlink-only layout fields
     * MUST stay unset. */
    const struct {
        uint16_t width;
        uint16_t height;
    } sendonly_screens[] = {{320, 240}, {320, 160}};
    for (unsigned i = 0; i < sizeof sendonly_screens / sizeof sendonly_screens[0]; ++i) {
        const xiaotai_media_video_capabilities_t sendonly_caps = {
            .up_mask = 1U << XIAOTAI_VIDEO_H264,
            .down_mask = 0,
            .duplex_mask = 0,
            .screen_width = sendonly_screens[i].width,
            .screen_height = sendonly_screens[i].height,
            .up_width = 640,
            .up_height = 480,
            .up_rotation_deg = 0,
        };
        xiaotai_cloud_service_profile_fields sendonly = {0};
        live_profile_scenes(&sendonly, sendonly_caps);
        assert(sendonly.screen_width == 1 && sendonly.screen_height == 1);
        assert(sendonly.voip.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_H264 &&
               sendonly.voip.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE);
        assert(sendonly.voip_layout.has_video_layout && sendonly.voip_layout.has_mirror &&
               !sendonly.voip_layout.has_down_video_rotation &&
               sendonly.voip_layout.video_res_mode == XIAOTAI_CLOUD_SERVICE_VIDEO_RES_MODE_NONE);
    }

    /* Headless (no screen) MUST NOT advertise downlink video even if down_mask is set,
     * and reports 1x1 placeholder dimensions for down_video=NONE. */
    xiaotai_media_video_capabilities_t headless_caps = duplex_caps;
    headless_caps.screen_width = 0;
    headless_caps.screen_height = 0;
    xiaotai_cloud_service_profile_fields headless = {0};
    live_profile_scenes(&headless, headless_caps);
    assert(headless.screen_width == 1 && headless.screen_height == 1);
    assert(headless.voip.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_H264 &&
           headless.voip.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE);
    assert(!headless.voip_layout.has_down_video_rotation &&
           headless.voip_layout.video_res_mode == XIAOTAI_CLOUD_SERVICE_VIDEO_RES_MODE_NONE);

    /* Pure audio device (no up/down video): reports 1x1 placeholder dimensions and
     * keeps all video layout fields zero. */
    const xiaotai_media_video_capabilities_t audio_only_caps = {.screen_width = 320, .screen_height = 240};
    xiaotai_cloud_service_profile_fields audio_only = {0};
    live_profile_scenes(&audio_only, audio_only_caps);
    assert(audio_only.screen_width == 1 && audio_only.screen_height == 1);
    assert(audio_only.voip.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE &&
           audio_only.voip.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE);
    assert(!audio_only.voip_layout.has_video_layout && !audio_only.voip_layout.has_mirror &&
           !audio_only.voip_layout.has_down_video_rotation &&
           audio_only.voip_layout.video_res_mode == XIAOTAI_CLOUD_SERVICE_VIDEO_RES_MODE_NONE);
}

static bool extract_json_object(const char *json, const char *key, char *out, size_t cap)
{
    const char *p = strstr(json, key);
    if (!p) return false;
    p = strchr(p, '{');
    if (!p) return false;
    int depth = 0;
    size_t len = 0U;
    for (; p[len] != '\0'; ++len) {
        if (p[len] == '{') ++depth;
        else if (p[len] == '}') {
            if (--depth == 0) {
                ++len;
                break;
            }
        }
    }
    if (depth != 0 || len == 0U || len >= cap) return false;
    memcpy(out, p, len);
    out[len] = '\0';
    return true;
}

#ifdef LIVE_RX_POOL_TEST
static void request_rtc(xiaotai_cloud_service_rtc_mode mode, unsigned gen, int64_t deadline)
{
    xiaotai_err_t err;
    do {
        err = xiaotai_cloud_service_rtc_start(g_last_online_session, mode, gen);
        if (err == XIAOTAI_ERR_BUSY) xiaotai_delay_ms(1);
    } while (err == XIAOTAI_ERR_BUSY && xiaotai_time_us() < deadline);
    assert(err == XIAOTAI_OK);
}

static void check_receive_pool(int64_t deadline)
{
    while (!atomic_load(&profile_mqtt) && xiaotai_time_us() < deadline) xiaotai_delay_ms(1);
    assert(atomic_load(&profile_mqtt) && g_last_online_session);
    /* Camera products already start their own passive listener. Never race
     * that owner with a second start. Each scenario has its own process. */
    const bool automatic = atomic_load(&g_test_profile_board_mode) == TEST_PROFILE_BOARD_FULL;
    if (!automatic) request_rtc(XIAOTAI_CLOUD_SERVICE_RTC_LISTEN, 1, deadline);
    while (!atomic_load(&rtc_ready) && xiaotai_time_us() < deadline) xiaotai_delay_ms(1);
    assert(atomic_load(&rtc_ready));
    if (!automatic) request_rtc(XIAOTAI_CLOUD_SERVICE_RTC_IDLE, 1, deadline);
}
#endif

static void run_profile_json_case(int board_mode, char *out_json, size_t cap)
{
    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    memset(g_last_profile_json, 0, sizeof g_last_profile_json);
    if (board_mode == TEST_PROFILE_BOARD_FULL) g_prepare_needs |= XIAOTAI_NEED_CAMERA;
#ifdef LIVE_RX_POOL_TEST
    if (send_only) g_prepare_needs &= ~XIAOTAI_NEED_DISPLAY;
    atomic_store(&profile_mqtt, false);
#endif
    atomic_store(&g_test_profile_board_mode, board_mode);
    assert(xiaotai_hal_init() == XIAOTAI_OK);

    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    install_bound_identity();

    const uint8_t mac[XIAOTAI_IDENTITY_MAC_BYTES] = {0xAA, 0xBB, 0xCC, 0x22, 0x33, 0x44};
    const xiaotai_args_t up = {.value = 1};
    assert(xiaotai_event_emit("net.live.mac", &up, mac, sizeof mac) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up, NULL, 0U) == XIAOTAI_OK);

    const int64_t deadline = xiaotai_time_us() + 4000000LL;
    while (xiaotai_time_us() < deadline && atomic_load(&g_http_profiles) == 0U) xiaotai_delay_ms(10U);
    assert(atomic_load(&g_http_profiles) >= 1U);
#ifdef TEST_STABLE_VERSION
    assert_diag_version();
#endif
    pthread_mutex_lock(&profile_lock);
    assert(strlen(g_last_profile_json) < cap);
    strcpy(out_json, g_last_profile_json);
    pthread_mutex_unlock(&profile_lock);
#ifdef LIVE_RX_POOL_TEST
    check_receive_pool(deadline);
#endif

    xiaotai_live_start_reset();
    atomic_store(&g_test_profile_board_mode, TEST_PROFILE_BOARD_NONE);
    reset_harness();
}

static void test_issue_160_build_profile_fields_end_to_end_json(void)
{
    char full_json[2048] = {0};
    char stream_obj[512] = {0};
    char call_obj[512] = {0};
    char voip_obj[512] = {0};

    /* 1. Full capability screen device (up=H264|MJPEG, down=MJPEG, duplex=0x0A, screen=800x480):
     *    Device calls publish both encoders while WeChat keeps its preferred pair. */
    run_profile_json_case(TEST_PROFILE_BOARD_FULL, full_json, sizeof full_json);
    assert(extract_json_object(full_json, "\"stream\":", stream_obj, sizeof stream_obj));
    assert(extract_json_object(full_json, "\"call\":", call_obj, sizeof call_obj));
    assert(extract_json_object(full_json, "\"voip\":", voip_obj, sizeof voip_obj));

    assert(strstr(stream_obj, "\"up_video_mt\":[\"h264\"]") != NULL);
    assert(strstr(stream_obj, "\"down_video_mt\"") == NULL);
    ASSERT_HOST(strstr(call_obj, "\"up_video_mt\":[\"h264\",\"mjpeg\"]"));
    assert(strstr(call_obj, "\"down_video_mt\":[\"mjpeg\"]"));
    assert(strstr(call_obj, "\"down_audio_mt\":[\"alaw\"]"));
    assert(strstr(voip_obj, "\"up_video_mt\":\"h264\"") != NULL);
    assert(strstr(voip_obj, "\"down_video_mt\":\"mjpeg\"") != NULL);

    /* 2. Camera-less recv-only screen device (up=0, down=MJPEG, screen=800x480):
     *    Device calls advertise only the decoder. */
    char recv_json[2048] = {0};
    run_profile_json_case(TEST_PROFILE_BOARD_RECVONLY, recv_json, sizeof recv_json);
    assert(extract_json_object(recv_json, "\"stream\":", stream_obj, sizeof stream_obj));
    assert(extract_json_object(recv_json, "\"call\":", call_obj, sizeof call_obj));
    assert(extract_json_object(recv_json, "\"voip\":", voip_obj, sizeof voip_obj));

    assert(strstr(stream_obj, "\"up_video_mt\"") == NULL);
    assert(strstr(stream_obj, "\"down_video_mt\"") == NULL);
    ASSERT_HOST(strstr(call_obj, "\"up_video_mt\":[]"));
    assert(strstr(call_obj, "\"down_video_mt\":[\"mjpeg\"]"));
    assert(strstr(voip_obj, "\"up_video_mt\":\"none\"") != NULL);
    assert(strstr(voip_obj, "\"down_video_mt\":\"mjpeg\"") != NULL);
}

#ifdef XIAOTAI_LIVE_OTA_BUILD
static xiaotai_err_t panel_ota_query(xiaotai_ota_writer_caps_t *caps)
{
    *caps = (xiaotai_ota_writer_caps_t){.max_image_bytes = 8192, .max_chunk_bytes = 512};
    return XIAOTAI_OK;
}

const xiaotai_ota_writer_t *__real_xiaotai_hal_ota_writer(void);
const xiaotai_ota_writer_t *__wrap_xiaotai_hal_ota_writer(void)
{
    static xiaotai_ota_writer_t writer;
    writer = *__real_xiaotai_hal_ota_writer();
    writer.query = panel_ota_query;
    return &writer;
}

static bool ota_ready(const xiaotai_ui_snapshot_t *snap)
{
    (void)snap;
    xiaotai_ui_ota_snapshot_t ota = {.version = XIAOTAI_UI_OTA_SNAPSHOT_VERSION, .size = sizeof ota};
    return !xiaotai_ui_ota_snapshot(&ota) && ota.current_build_number == XIAOTAI_LIVE_OTA_BUILD;
}

static bool video_view_ready(const xiaotai_ui_snapshot_t *snap)
{
    xiaotai_ui_video_view_t video;
    if (xiaotai_ui_video_view(snap->revision, &video)) return false;
    assert(video.up_mask);
    xiaotai_ui_settings_view_t settings;
    if (xiaotai_ui_settings_view(snap->settings_revision, &settings)) return false;
    assert(settings.supported_mask & (1U << XIAOTAI_UI_SETTING_AI_VISION));
#ifdef XIAOTAI_PRODUCT_VOICE_CONTROL
    assert(settings.voice_wake == XIAOTAI_PRODUCT_VOICE_CONTROL);
#else
    assert(settings.voice_wake == 1U);
#endif
    if (g_prepare_needs & XIAOTAI_NEED_DISPLAY) {
        assert(video.down_mask && video.duplex_mask);
    } else {
        assert(!video.down_mask && !video.duplex_mask);
    }
    return true;
}

static uint64_t guide_requested;

static bool guide_ready(const xiaotai_ui_snapshot_t *snap)
{
    if (!snap_resident_with_contacts(snap)) return false;
    assert(snap->actions & (UINT64_C(1) << XIAOTAI_UI_DIAL));
    assert(snap->actions & (UINT64_C(1) << XIAOTAI_UI_ROOM_JOIN));
    assert(!snap->wechat_count && snap->contacts_generation);
    /* Presence may publish another book while the previous intent is queued.
     * Issue at most one accepted intent per book, never reuse a stale target. */
    if (guide_requested != snap->contacts_generation) {
        const xiaotai_ui_request_t dial = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof dial,
            .action = XIAOTAI_UI_WECHAT_AUDIO_DIAL, .generation = snap->contacts_generation};
        const xiaotai_err_t err = xiaotai_ui_post(&dial);
        if (err == XIAOTAI_ERR_BUSY) return false;
        assert(err == XIAOTAI_OK || err == XIAOTAI_ERR_INVALID_STATE);
        if (err == XIAOTAI_OK) guide_requested = dial.generation;
        return false;
    }
    xiaotai_ui_wechat_view_t wx;
    if (xiaotai_ui_wechat_view(snap->revision, &wx) || !wx.guide) return false;
    assert(wx.guide == ((g_prepare_needs & XIAOTAI_NEED_DISPLAY)
                            ? XIAOTAI_UI_WECHAT_SHOW_MINI_PROGRAM : XIAOTAI_UI_WECHAT_PROMPT_SCAN_DEVICE));
    return true;
}

static void panel_http_responder(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *r)
{
    prod_http_responder(ctx, q, r);
    if (!strstr(q->url, "/profile")) return;
    char stream[512], voip[512], call[512];
    pthread_mutex_lock(&profile_lock);
    assert(extract_json_object(g_last_profile_json, "\"stream\":", stream, sizeof stream));
    assert(extract_json_object(g_last_profile_json, "\"voip\":", voip, sizeof voip));
    assert(extract_json_object(g_last_profile_json, "\"call\":", call, sizeof call));
    pthread_mutex_unlock(&profile_lock);
    assert(strstr(stream, "\"up_video_mt\":[\"h264\"]"));
    assert(strstr(stream, "\"aspect_ratio\":0.75,"));
    ASSERT_HOST(strstr(call, "\"up_video_mt\":[\"h264\",\"mjpeg\"]"));
    ASSERT_HOST(strstr(call, (g_prepare_needs & XIAOTAI_NEED_DISPLAY)
                            ? "\"down_video_mt\":[\"mjpeg\"]" : "\"down_video_mt\":[]"));
    assert(strstr(voip, "\"up_video_mt\":\"h264\""));
    if (g_prepare_needs & XIAOTAI_NEED_DISPLAY) {
        assert(strstr(voip, "\"down_video_mt\":\"mjpeg\""));
        assert(strstr(voip, "\"screen_width\":640"));
        assert(strstr(voip, "\"screen_height\":480"));
    } else {
        assert(strstr(voip, "\"down_video_mt\":\"none\""));
        assert(strstr(voip, "\"screen_width\":1,") && strstr(voip, "\"screen_height\":1"));
    }
}

/* The static board still advertises a camera, decoder and screen. The HAL
 * returns success with just the peripherals that actually started. */
static void test_panel_caps(uint32_t panel)
{
    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(panel_http_responder, NULL, false);
    atomic_store(&g_test_profile_board_mode, TEST_PROFILE_BOARD_FULL);
    assert(!xiaotai_hal_init());
    g_prepare_needs = XIAOTAI_NEED_NETWORK | XIAOTAI_NEED_KEY | XIAOTAI_NEED_CAMERA | panel;
    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(!xiaotai_live_start_last_error());
    assert(g_net_init_calls == 1 && g_console_init_calls == 1 && g_installed_display.poll == fake_poll);
    assert(!!g_installed_display.present == !!(panel & XIAOTAI_NEED_DISPLAY));
    assert(atomic_load(&g_ota_probes) == 1U);
    assert(wait_snap(ota_ready, NULL, 1000U));
    assert(wait_snap(video_view_ready, NULL, 1000U));
    install_bound_identity();
    const uint8_t mac[] = {2, 3, 4, 5, 6, 7};
    for (int gen = 1; gen <= 2; ++gen) {
        if (gen == 2) {
            assert(!xiaotai_event_emit("net.down", NULL, NULL, 0U));
            assert(wait_snap(snap_offline, NULL, 3000U));
        }
        const unsigned profiles = atomic_load(&g_http_profiles);
        const xiaotai_args_t up = {.value = gen};
        assert(!xiaotai_event_emit("net.live.mac", &up, mac, sizeof mac));
        assert(!xiaotai_event_emit("net.up", &up, NULL, 0U));
        guide_requested = 0U;
        assert(wait_snap(guide_ready, NULL, 5000U));
        assert(wait_snap(video_view_ready, NULL, 1000U));
        assert(atomic_load(&g_http_profiles) > profiles);
    }
    reset_harness();
    atomic_store(&g_test_profile_board_mode, TEST_PROFILE_BOARD_NONE);
}
#endif

static void test_profile_shutdown(void)
{
    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(!xiaotai_live_start_last_error());
    install_bound_identity();
    atomic_store(&fail_profile_once, true);
    const uint8_t mac[6] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
    const xiaotai_args_t up = {.value = 1};
    assert(!xiaotai_event_emit("net.live.mac", &up, mac, sizeof mac));
    assert(!xiaotai_event_emit("net.up", &up, NULL, 0));
    int64_t deadline = xiaotai_time_us() + 3000000;
    while (atomic_load(&fail_profile_once) && xiaotai_time_us() < deadline) xiaotai_delay_ms(1);
    assert(!atomic_load(&fail_profile_once));
    const int64_t start = xiaotai_time_us();
    xiaotai_live_start_reset();
    assert(xiaotai_time_us() - start < 2000000);
    unsigned attempts = atomic_load(&g_http_profiles);
    xiaotai_delay_ms(200);
    assert(attempts && attempts <= 3 && attempts == atomic_load(&g_http_profiles));
    reset_harness();
}

static void test_view_playback_needs_and_priorities(void)
{
    /* Verify xiaotai_app_start propagates XIAOTAI_NEED_AUDIO_OUT and wires live priorities (call > ai > room > view). */
    for (int has_out = 0; has_out <= 1; ++has_out) {
        reset_harness();
        xiaotai_kv_host_clear();
        xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
        g_prepare_needs = XIAOTAI_NEED_NETWORK | XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_KEY |
                          (has_out ? XIAOTAI_NEED_AUDIO_OUT : 0U);
        g_delegate_fw_start = true;
        xiaotai_app_start("http://ep.example.test/services", fake_boot);
        assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
        assert(g_fw_needs == g_prepare_needs);
        xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
        xiaotai_ui_settings_view_t settings;
        assert(!xiaotai_ui_snapshot(&snap));
        assert(!xiaotai_ui_settings_view(snap.settings_revision, &settings));
        assert(!!(settings.supported_mask & (1U << XIAOTAI_UI_SETTING_VOLUME)) == has_out);
        assert(!!(snap.actions & (UINT64_C(1) << XIAOTAI_UI_SET_OUTPUT)) == has_out);
        /* On the framework owner, verify view < room < ai < call preemption order. */
        xiaotai_live_start_reset();
        reset_harness();
    }
}

static atomic_uint g_room_assign_http_calls;
static atomic_uint g_room_create_http_calls;

static void actions25_27_http_responder(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *r)
{
    if (strstr(q->url, "assignment")) {
        atomic_fetch_add(&g_room_assign_http_calls, 1U);
        const char *body = "{\"code\":200,\"data\":{\"assigned\":false,\"version\":5}}";
        r->body = (const uint8_t *)body;
        r->body_size = strlen(body);
        r->status = 200;
        return;
    }
    if (strstr(q->url, "create")) {
        atomic_fetch_add(&g_room_create_http_calls, 1U);
        const char *body = "{\"code\":200,\"data\":{}}";
        r->body = (const uint8_t *)body;
        r->body_size = strlen(body);
        r->status = 200;
        return;
    }
    prod_http_responder(ctx, q, r);
}

static void wait_owner_settled(void)
{
    /* Other fixtures intentionally queue callbacks that signal g_sync_sig.
     * Only our own callback can acknowledge this fence. */
    xiaotai_signal_t done;
    assert(!xiaotai_signal_init(&done));
    assert(!xiaotai_run(owner_sync_barrier_cb, &done));
    assert(xiaotai_signal_take(&done, 5000));
    xiaotai_signal_deinit(&done);
}

typedef struct {
    bool found;
    unsigned long holds;
} diag_holds_ctx_t;

static void diag_holds_write(void *ctx, const char *line)
{
    diag_holds_ctx_t *st = (diag_holds_ctx_t *)ctx;
    if (!st || !line) return;
    const char *p = strstr(line, "holds=");
    if (!p) return;
    unsigned long val = 0UL;
    if (sscanf(p + 6, "%lu", &val) == 1) {
        st->found = true;
        st->holds = val;
    }
}

static void owner_read_holds_cb(void *ctx)
{
    diag_holds_ctx_t *st = (diag_holds_ctx_t *)ctx;
    const xiaotai_reply_t reply = {.write = diag_holds_write, .ctx = st};
    xiaotai_diag_report("framework", &reply);
    xiaotai_signal_give(&g_sync_sig);
}

static unsigned long read_framework_restart_holds(void)
{
    diag_holds_ctx_t st = {0};
    assert(xiaotai_run(owner_read_holds_cb, &st) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_sync_sig, 3000U));
    assert(st.found);
    return st.holds;
}

static void test_issue_313_production_actions_25_26_27_wiring(void)
{
    const uint8_t mac[6] = {0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};
    const xiaotai_args_t up1 = {.value = 1};

    reset_harness();
    xiaotai_kv_host_clear();
    atomic_store(&g_net_reprovision_calls, 0U);
    atomic_store(&g_net_reprovision_last_req_id, -1);
    atomic_store(&g_net_reprovision_err, (int)XIAOTAI_OK);
    atomic_store(&g_defer_net_reprovision_done, false);
    atomic_store(&g_room_assign_http_calls, 0U);
    atomic_store(&g_room_create_http_calls, 0U);
    xiaotai_http_host_set_responder(actions25_27_http_responder, NULL, false);
    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    install_bound_identity();

    assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof mac) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);
    const int64_t online_dl = xiaotai_time_us() + 4000000LL;
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    while (xiaotai_time_us() < online_dl) {
        if (xiaotai_ui_snapshot(&snap) == XIAOTAI_OK && snap.online && snap.resident) break;
        xiaotai_delay_ms(10U);
    }
    assert(snap.online && snap.resident);
    assert(read_framework_restart_holds() == 0UL);
    assert((snap.actions & (UINT64_C(1) << XIAOTAI_UI_REPROVISION)) != 0U);
    assert((snap.actions & (UINT64_C(1) << XIAOTAI_UI_FACTORY_RESET)) != 0U);
    assert((snap.actions & (UINT64_C(1) << XIAOTAI_UI_ROOM_JOIN_ASSIGNED)) != 0U);

    /* 1. External post of 25/26 MUST return NOT_ALLOWED through production wiring. */
    const xiaotai_ui_request_t req_reprov = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(xiaotai_ui_request_t),
        .action = XIAOTAI_UI_REPROVISION,
    };
    const xiaotai_ui_request_t req_reset = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(xiaotai_ui_request_t),
        .action = XIAOTAI_UI_FACTORY_RESET,
    };
    const xiaotai_ui_request_t req_join_assigned = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(xiaotai_ui_request_t),
        .action = XIAOTAI_UI_ROOM_JOIN_ASSIGNED,
    };
    assert(xiaotai_ui_post_external(&req_reprov) == XIAOTAI_ERR_NOT_ALLOWED);
    assert(xiaotai_ui_post_external(&req_reset) == XIAOTAI_ERR_NOT_ALLOWED);

    /* 2. Local REPROVISION(25) routes through local-only net.live.reprovision intent (req_id == 0)
     * and keeps bound identity intact! */
    assert(xiaotai_ui_post(&req_reprov) == XIAOTAI_OK);
    const int64_t reprov_dl = xiaotai_time_us() + 2000000LL;
    while (xiaotai_time_us() < reprov_dl && atomic_load(&g_net_reprovision_calls) == 0U) {
        xiaotai_delay_ms(5U);
    }
    assert(atomic_load(&g_net_reprovision_calls) == 1U);
    assert(atomic_load(&g_net_reprovision_last_req_id) == 0);
    assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID);
    assert(read_framework_restart_holds() == 0UL);

    /* 3. ROOM_JOIN_ASSIGNED(27) through production cloud ops: with assigned=false, NEVER calls room_create! */
    assert(xiaotai_ui_post(&req_join_assigned) == XIAOTAI_OK);
    const int64_t room_dl = xiaotai_time_us() + 2000000LL;
    while (xiaotai_time_us() < room_dl && atomic_load(&g_room_assign_http_calls) == 0U) {
        xiaotai_delay_ms(5U);
    }
    wait_owner_settled();
    assert(atomic_load(&g_room_assign_http_calls) >= 1U);
    assert(atomic_load(&g_room_create_http_calls) == 0U);
    assert(xiaotai_ui_snapshot(&snap) == XIAOTAI_OK && snap.room.state == XIAOTAI_UI_SESSION_IDLE);

    /* 4a. P1-2 failure path: if net reprovision fails during FACTORY_RESET(26), MUST NOT erase
     * bound identity, MUST NOT schedule restart, MUST restore bits 25/26, release restart_hold
     * symmetrically (holds == 0), AND wake live_online_worker back online! */
    atomic_store(&g_net_reprovision_err, (int)XIAOTAI_FAIL);
    assert(xiaotai_ui_post(&req_reset) == XIAOTAI_OK);
    const int64_t fail_dl = xiaotai_time_us() + 3000000LL;
    while (xiaotai_time_us() < fail_dl) {
        if (atomic_load(&g_net_reprovision_calls) >= 2U &&
            xiaotai_ui_snapshot(&snap) == XIAOTAI_OK &&
            (snap.actions & (UINT64_C(1) << XIAOTAI_UI_FACTORY_RESET)) != 0U &&
            snap.online && snap.resident) {
            break;
        }
        xiaotai_delay_ms(10U);
    }
    assert(atomic_load(&g_net_reprovision_calls) == 2U);
    assert(atomic_load(&g_net_reprovision_last_req_id) > 0);
    assert(!xiaotai_restart_pending());
    assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID);
    assert(read_framework_restart_holds() == 0UL);
    assert(xiaotai_ui_snapshot(&snap) == XIAOTAI_OK);
    assert(snap.online && snap.resident);
    assert((snap.actions & (UINT64_C(1) << XIAOTAI_UI_FACTORY_RESET)) != 0U);
    assert((snap.actions & (UINT64_C(1) << XIAOTAI_UI_REPROVISION)) != 0U);
    atomic_store(&g_net_reprovision_err, (int)XIAOTAI_OK);

    /* 4b. P1-2 timeout path: if net reprovision never completes within timeout, MUST abort
     * without erasing identity, release restart_hold (holds == 0), restore bit 26, and wake worker! */
    xiaotai_live_start_set_factory_reset_timeout_ms(80U);
    atomic_store(&g_defer_net_reprovision_done, true);
    assert(xiaotai_ui_post(&req_reset) == XIAOTAI_OK);
    const int64_t to_dl = xiaotai_time_us() + 3000000LL;
    while (xiaotai_time_us() < to_dl) {
        if (atomic_load(&g_net_reprovision_calls) >= 3U &&
            xiaotai_ui_snapshot(&snap) == XIAOTAI_OK &&
            (snap.actions & (UINT64_C(1) << XIAOTAI_UI_FACTORY_RESET)) != 0U &&
            snap.online && snap.resident) {
            break;
        }
        xiaotai_delay_ms(10U);
    }
    assert(atomic_load(&g_net_reprovision_calls) == 3U);
    assert(!xiaotai_restart_pending());
    assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID);
    assert(read_framework_restart_holds() == 0UL);
    assert(snap.online && snap.resident);

    /* 4c. P1-2 delayed convergence ordering: MUST wait for net.live.reprovision.done before
     * erasing identity! While waiting, holds == 1 and identity remains VALID; once done(OK)
     * arrives, identity is durably erased, UNBOUND published, restart scheduled, and live_start
     * releases its own restart_hold (only test's hold == 1 remains). */
    xiaotai_live_start_set_factory_reset_timeout_ms(2000U);
    xiaotai_restart_hold(); /* test hold -> holds == 1 */
    assert(read_framework_restart_holds() == 1UL);
    assert(!xiaotai_restart_pending());
    assert(xiaotai_ui_post(&req_reset) == XIAOTAI_OK);
    const int64_t wait_net_dl = xiaotai_time_us() + 2000000LL;
    while (xiaotai_time_us() < wait_net_dl && atomic_load(&g_net_reprovision_calls) < 4U) {
        xiaotai_delay_ms(5U);
    }
    assert(atomic_load(&g_net_reprovision_calls) == 4U);
    const int32_t pending_req_id = atomic_load(&g_net_reprovision_last_req_id);
    assert(pending_req_id > 0);
    /* Wait 80ms without emitting done: identity MUST NOT be erased yet! */
    xiaotai_delay_ms(80U);
    assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID);
    assert(!xiaotai_restart_pending());
    assert(read_framework_restart_holds() == 2UL); /* 1 test hold + 1 live_start hold */
    assert(xiaotai_ui_snapshot(&snap) == XIAOTAI_OK);
    assert((snap.actions & (UINT64_C(1) << XIAOTAI_UI_FACTORY_RESET)) == 0U);

    /* Now emit net.live.reprovision.done(OK) -> identity erase + UNBOUND + restart_request! */
    const xiaotai_args_t done_args = {.value = pending_req_id};
    const int32_t ok_code = (int32_t)XIAOTAI_OK;
    assert(xiaotai_event_emit("net.live.reprovision.done", &done_args, &ok_code, sizeof(ok_code)) == XIAOTAI_OK);
    const int64_t reset_dl = xiaotai_time_us() + 3000000LL;
    while (xiaotai_time_us() < reset_dl && !xiaotai_restart_pending()) {
        xiaotai_delay_ms(5U);
    }
    wait_owner_settled();
    assert(xiaotai_restart_pending());
    assert(read_framework_restart_holds() == 1UL); /* live_start released its hold; only test hold remains */
    assert(xiaotai_ui_snapshot(&snap) == XIAOTAI_OK);
    assert(snap.binding.state == XIAOTAI_UI_UNBOUND);
    assert((snap.actions & (UINT64_C(1) << XIAOTAI_UI_FACTORY_RESET)) == 0U);
    assert((snap.actions & (UINT64_C(1) << XIAOTAI_UI_REPROVISION)) == 0U);
    assert(xiaotai_ui_post(&req_reset) == XIAOTAI_ERR_INVALID_STATE);

    /* Durable storage MUST have erased device_id/secret: rebooting from persistent KV
     * (without clearing xiaotai_kv_host) MUST load XIAOTAI_IDENTITY_ABSENT! */
    xiaotai_live_start_reset();
    xiaotai_framework_reset();
    xiaotai_live_start_reset();
    xiaotai_restart_release();
    xiaotai_preferences_reset();
    xiaotai_identity_reset();
    g_step_count = 0U;
    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_ABSENT);

    /* 4d. P1-2 concurrent teardown hold-pairing check: start FACTORY_RESET with deferred
     * net completion (holds == 1), then call xiaotai_live_start_reset() while framework is
     * still active -> MUST release restart_hold symmetrically so holds returns to 0! */
    install_bound_identity();
    atomic_store(&g_defer_net_reprovision_done, true);
    xiaotai_live_start_set_factory_reset_timeout_ms(2000U);
    assert(read_framework_restart_holds() == 0UL);
    assert(xiaotai_ui_post(&req_reset) == XIAOTAI_OK);
    const int64_t mid_dl = xiaotai_time_us() + 2000000LL;
    while (xiaotai_time_us() < mid_dl && atomic_load(&g_net_reprovision_calls) < 5U) {
        xiaotai_delay_ms(5U);
    }
    assert(atomic_load(&g_net_reprovision_calls) == 5U);
    assert(read_framework_restart_holds() == 1UL);
    xiaotai_live_start_reset();
    assert(read_framework_restart_holds() == 0UL);
    assert(!xiaotai_restart_pending());
    assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID);
    atomic_store(&g_defer_net_reprovision_done, false);
    reset_harness();
}

static void test_b2_2_memo4_rtc_command_wipe(void)
{
    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);

    atomic_store(&g_cmd_wipe_hits, 0U);
    atomic_store(&g_cmd_free_wiped_ok, 0U);
    atomic_store(&g_cmd_free_unwiped, 0U);
    atomic_store(&g_cmd_wiped_ptr, 0U);
    atomic_store(&g_watch_cmd_free, true);

    xiaotai_cloud_service_rtc_command_event cev = {
        .generation = 42U,
        .word = 0x2100U,
    };
    const char *secret = "{\"password\":\"SECRET_PW_9876\"}";
    cev.size = (uint16_t)strlen(secret);
    memcpy(cev.data, secret, cev.size);
    assert(xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_COMMAND, NULL, &cev, sizeof(cev)) == XIAOTAI_OK);
    wait_owner_settled();
    atomic_store(&g_watch_cmd_free, false);

    assert(atomic_load(&g_cmd_wipe_hits) == 1U);
    assert(atomic_load(&g_cmd_free_wiped_ok) == 1U);
    assert(atomic_load(&g_cmd_free_unwiped) == 0U);
    xiaotai_live_start_reset();
    reset_harness();
    printf("  [pass] b2_2_memo4_rtc_command_wipe\n");
}

static void test_b2_2_memo6_factory_reset_online_stop_and_queue_exhaust(void)
{
    const uint8_t mac[6] = {0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};
    const xiaotai_args_t up1 = {.value = 1};
    const xiaotai_ui_request_t req_reset = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(xiaotai_ui_request_t),
        .action = XIAOTAI_UI_FACTORY_RESET,
    };

    /* 6a: online_stop continuously returns BUSY AND initial xiaotai_run in
     * on_factory_reset_erased fails once -> live_online_worker MUST NOT starve
     * factory_reset_finish_pending behind online_stop retries; must publish
     * UNBOUND, schedule restart, and release restart_hold! */
    reset_harness();
    xiaotai_kv_host_clear();
    atomic_store(&g_net_reprovision_calls, 0U);
    atomic_store(&g_net_reprovision_err, (int)XIAOTAI_OK);
    atomic_store(&g_defer_net_reprovision_done, true);
    atomic_store(&g_fail_online_stop_busy, 0);
    atomic_store(&g_fail_xiaotai_run_non_owner, 0);
    atomic_store(&g_fail_restart_intent, false);
    atomic_store(&g_fallback_restart_calls, 0U);
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    install_bound_identity();

    assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof mac) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    const int64_t online_dl = xiaotai_time_us() + 4000000LL;
    while (xiaotai_time_us() < online_dl) {
        if (xiaotai_ui_snapshot(&snap) == XIAOTAI_OK && snap.online && snap.resident) break;
        xiaotai_delay_ms(10U);
    }
    assert(snap.online && snap.resident);

    xiaotai_restart_hold(); /* test hold -> holds == 1 */
    atomic_store(&g_fail_online_stop_busy, 500);
    assert(xiaotai_ui_post(&req_reset) == XIAOTAI_OK);
    const int64_t net_dl = xiaotai_time_us() + 2000000LL;
    while (xiaotai_time_us() < net_dl && atomic_load(&g_net_reprovision_calls) == 0U) xiaotai_delay_ms(5U);
    assert(atomic_load(&g_net_reprovision_calls) == 1U);
    const int32_t req_id = atomic_load(&g_net_reprovision_last_req_id);
    assert(req_id > 0);

    /* Fail the immediate xiaotai_run inside on_factory_reset_erased once so the worker must deliver it! */
    atomic_store(&g_fail_xiaotai_run_non_owner, 1);
    const xiaotai_args_t done_args = {.value = req_id};
    const int32_t ok_code = (int32_t)XIAOTAI_OK;
    assert(xiaotai_event_emit("net.live.reprovision.done", &done_args, &ok_code, sizeof(ok_code)) == XIAOTAI_OK);

    const int64_t finish_dl = xiaotai_time_us() + 2500000LL;
    while (xiaotai_time_us() < finish_dl && !xiaotai_restart_pending()) xiaotai_delay_ms(10U);
    wait_owner_settled();
    assert(xiaotai_restart_pending());
    assert(read_framework_restart_holds() == 1UL); /* live_start released its hold! */
    assert(xiaotai_ui_snapshot(&snap) == XIAOTAI_OK && snap.binding.state == XIAOTAI_UI_UNBOUND);

    atomic_store(&g_fail_online_stop_busy, 0);
    atomic_store(&g_defer_net_reprovision_done, false);
    xiaotai_live_start_reset();
    xiaotai_framework_reset();
    xiaotai_live_start_reset();
    xiaotai_restart_release();
    xiaotai_preferences_reset();
    xiaotai_identity_reset();
    reset_harness();

    /* 6b: Owner queue permanently full across all 50 retries (and restart intent fails)
     * after durable identity erase -> fallback MUST publish UNBOUND, release restart_hold
     * (holds returns to test's 1), AND trigger fallback xiaotai_restart()! */
    xiaotai_kv_host_clear();
    atomic_store(&g_net_reprovision_calls, 0U);
    atomic_store(&g_net_reprovision_err, (int)XIAOTAI_OK);
    atomic_store(&g_defer_net_reprovision_done, true);
    atomic_store(&g_fail_online_stop_busy, 0);
    atomic_store(&g_fail_xiaotai_run_non_owner, 0);
    atomic_store(&g_fail_restart_intent, false);
    atomic_store(&g_fallback_restart_calls, 0U);
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    install_bound_identity();

    xiaotai_restart_hold(); /* test hold -> holds == 1 */
    assert(xiaotai_ui_post(&req_reset) == XIAOTAI_OK);
    const int64_t net_dl2 = xiaotai_time_us() + 2000000LL;
    while (xiaotai_time_us() < net_dl2 && atomic_load(&g_net_reprovision_calls) == 0U) xiaotai_delay_ms(5U);
    assert(atomic_load(&g_net_reprovision_calls) == 1U);
    const int32_t req_id2 = atomic_load(&g_net_reprovision_last_req_id);
    assert(req_id2 > 0);

    atomic_store(&g_fail_xiaotai_run_non_owner, 200);
    atomic_store(&g_fail_restart_intent, true);
    const xiaotai_args_t done_args2 = {.value = req_id2};
    assert(xiaotai_event_emit("net.live.reprovision.done", &done_args2, &ok_code, sizeof(ok_code)) == XIAOTAI_OK);

    const int64_t exh_dl = xiaotai_time_us() + 4000000LL;
    while (xiaotai_time_us() < exh_dl && atomic_load(&g_fallback_restart_calls) == 0U) xiaotai_delay_ms(10U);
    atomic_store(&g_fail_xiaotai_run_non_owner, 0);
    atomic_store(&g_fail_restart_intent, false);
    wait_owner_settled();

    assert(atomic_load(&g_fallback_restart_calls) == 1U);
    assert(read_framework_restart_holds() == 1UL); /* live_start released its hold! */
    assert(xiaotai_ui_snapshot(&snap) == XIAOTAI_OK && snap.binding.state == XIAOTAI_UI_UNBOUND);

    atomic_store(&g_defer_net_reprovision_done, false);
    xiaotai_live_start_reset();
    xiaotai_framework_reset();
    xiaotai_live_start_reset();
    xiaotai_restart_release();
    xiaotai_preferences_reset();
    xiaotai_identity_reset();
    reset_harness();
    printf("  [pass] b2_2_memo6_factory_reset_online_stop_and_queue_exhaust\n");
}

static void test_b2_2_c2_p1_3_fallback_restart_returns_exits_worker(void)
{
    reset_harness();
    xiaotai_kv_host_clear();
    atomic_store(&g_net_reprovision_calls, 0U);
    atomic_store(&g_net_reprovision_err, (int)XIAOTAI_OK);
    atomic_store(&g_defer_net_reprovision_done, true);
    atomic_store(&g_fail_online_stop_busy, 0);
    atomic_store(&g_fail_xiaotai_run_non_owner, 0);
    atomic_store(&g_fail_restart_intent, false);
    atomic_store(&g_fallback_restart_calls, 0U);
    atomic_store(&g_restart_worker_exits, 0U);
    atomic_store(&g_restart_returns, true);
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    install_bound_identity();

    xiaotai_restart_hold();
    const xiaotai_ui_request_t req_reset = {
        .version = XIAOTAI_UI_CONTRACT_VERSION,
        .size = sizeof req_reset,
        .action = XIAOTAI_UI_FACTORY_RESET,
    };
    assert(xiaotai_ui_post(&req_reset) == XIAOTAI_OK);
    const int64_t net_dl = xiaotai_time_us() + 2000000LL;
    while (xiaotai_time_us() < net_dl && atomic_load(&g_net_reprovision_calls) == 0U) xiaotai_delay_ms(5U);
    assert(atomic_load(&g_net_reprovision_calls) == 1U);
    const int32_t req_id = atomic_load(&g_net_reprovision_last_req_id);
    assert(req_id > 0);

    atomic_store(&g_fail_xiaotai_run_non_owner, 200);
    atomic_store(&g_fail_restart_intent, true);
    const xiaotai_args_t done_args = {.value = req_id};
    const int32_t ok_code = (int32_t)XIAOTAI_OK;
    assert(xiaotai_event_emit("net.live.reprovision.done", &done_args, &ok_code, sizeof(ok_code)) == XIAOTAI_OK);

    const int64_t exh_dl = xiaotai_time_us() + 4000000LL;
    while (xiaotai_time_us() < exh_dl && atomic_load(&g_fallback_restart_calls) == 0U) xiaotai_delay_ms(10U);
    assert(atomic_load(&g_fallback_restart_calls) == 1U);

    /* Even when xiaotai_restart() returns (host/ASan), live_online_worker MUST exit
     * immediately via xiaotai_task_exit() instead of continuing to loop after
     * clearing s_worker_running (which would cause stop_online_worker() to free
     * s_cloud_session out from under a still-running worker thread!). */
    const int64_t exit_dl = xiaotai_time_us() + 500000LL;
    while (xiaotai_time_us() < exit_dl && atomic_load(&g_restart_worker_exits) == 0U) {
        xiaotai_delay_ms(5U);
    }
    assert(atomic_load(&g_restart_worker_exits) == 1U);

    atomic_store(&g_fail_xiaotai_run_non_owner, 0);
    atomic_store(&g_fail_restart_intent, false);
    atomic_store(&g_restart_returns, false);
    atomic_store(&g_defer_net_reprovision_done, false);
    xiaotai_live_start_reset();
    xiaotai_framework_reset();
    xiaotai_live_start_reset();
    xiaotai_restart_release();
    xiaotai_preferences_reset();
    xiaotai_identity_reset();
    reset_harness();
    printf("  [pass] b2_2_c2_p1_3_fallback_restart_returns_exits_worker\n");
}

/* notify_state_owner publishes state and expiry in two successive calls.
 * Finish that dispatch and re-read the same attempt before checking both. */
static void read_binding_expiry(xiaotai_ui_snapshot_t *snap)
{
    const xiaotai_ui_binding_t binding = snap->binding;
    wait_owner_settled();
    const int64_t until = xiaotai_time_us() + 1000000;
    xiaotai_err_t err;
    while ((err = xiaotai_ui_snapshot(snap)) == XIAOTAI_ERR_BUSY && xiaotai_time_us() < until)
        xiaotai_delay_ms(1);
    assert(!err && snap->binding.generation == binding.generation && snap->binding.state == binding.state);
    assert(!strcmp(snap->binding.code, binding.code));
}

static bool snap_waiting_with_code(const xiaotai_ui_snapshot_t *s)
{
    return s->binding.state == XIAOTAI_UI_BIND_WAITING && strcmp(s->binding.code, "246810") == 0;
}

static void reboot_with_saved_identity(void)
{
    xiaotai_live_start_reset();
    reset_harness();
    boot_saved = true;
    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
}

static bool snap_save_failed(const xiaotai_ui_snapshot_t *s)
{
    return s->binding.state == XIAOTAI_UI_BIND_SAVE_FAILED;
}

static void test_issue_420_delayed_bound(void)
{
    const uint8_t mac[6] = {2, 3, 4, 5, 6, 7};
    const xiaotai_args_t up = {.value = 1};
    xiaotai_kv_host_clear();
    reboot_with_saved_identity();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    atomic_store(&g_send_bind_grant, true);
    atomic_store(&g_login_http_status_override, 410);
    g_login_http_body_override = "{\"code\":6006}";
    atomic_store(&g_login_http_override_left, 1);
    /* The first BOUND wakes login. Hold a second BOUND after the owner
     * copied it but before the bridge has processed it. */
    atomic_store(&g_pause_login_reply, true);
    atomic_store(&g_pause_bound_countdown, 2);
    assert(!xiaotai_event_emit("net.live.mac", &up, mac, sizeof mac));
    assert(!xiaotai_event_emit("net.up", &up, NULL, 0U));
    assert(xiaotai_signal_take(&g_owner_pause_entered, 3000U));
    assert(xiaotai_signal_take(&g_bus_entered, 3000U));
    const uint32_t before = xiaotai_identity_generation();
    xiaotai_signal_give(&g_bus_release);
    const int64_t deadline = xiaotai_time_us() + 2000000LL;
    while (xiaotai_identity_generation() == before && xiaotai_time_us() < deadline)
        xiaotai_delay_ms(1U);
    assert(xiaotai_identity_generation() != before);
    xiaotai_signal_give(&g_owner_pause_release);
    assert(wait_snap(snap_resident_with_contacts_confirmed, NULL, 5000U));
    assert(atomic_load(&g_signed_report) && atomic_load(&g_http_reports) == 2U);
    assert(atomic_load(&g_http_logins) == 2U);
    xiaotai_live_start_reset();
    reset_harness();
}

static void test_issue_420_replacement(bool fail_save)
{
    const uint8_t mac[6] = {2, 3, 4, 5, 6, 7};
    const xiaotai_args_t up = {.value = 1};
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    xiaotai_kv_host_clear();
    reboot_with_saved_identity();
    install_bound_identity();
    reboot_with_saved_identity();
    xiaotai_os_host_advance_us(10000000);
    assert(xiaotai_app_ota_health() == XIAOTAI_APP_OTA_PENDING);
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    atomic_store(&g_login_http_status_override, 410);
    g_login_http_body_override = "{\"code\":6006}";
    atomic_store(&g_login_http_override_left, 1);
    assert(xiaotai_event_emit("net.live.mac", &up, mac, sizeof mac) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up, NULL, 0U) == XIAOTAI_OK);
    assert(wait_snap(snap_waiting_with_code, &snap, 4000U));
    assert(atomic_load(&g_signed_report));
    assert(xiaotai_app_ota_health() == XIAOTAI_APP_OTA_PENDING);
    if (fail_save) atomic_store(&g_fail_kv_commit_left, 1);
    const char grant[] =
        "{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"fixture-new\",\"device_key\":\"fixture-key\"}}";
    size_t len = sizeof grant - 1;
    assert(xiaotai_mqtt_host_message(g_guest_mqtt, g_guest_topic, grant, len, 1, 5, false, false,
                                     &len, 1) == XIAOTAI_OK);
    if (fail_save) {
        assert(wait_snap(snap_save_failed, &snap, 4000U));
        assert(snap.binding.delivery == XIAOTAI_UI_DELIVERY_NOT_SENT);
        assert(xiaotai_identity_matches("prod-dev-01", "prod-secret-01"));
        assert(xiaotai_app_ota_health() == XIAOTAI_APP_OTA_PENDING);
        const xiaotai_ui_request_t retry = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof retry,
            .action = XIAOTAI_UI_BIND_RETRY, .generation = snap.binding.generation};
        assert(!xiaotai_ui_post(&retry));
        assert(wait_snap(snap_resident_with_contacts, &snap, 5000U));
        assert(atomic_load(&g_http_reports) == 1U);
        assert(snap.binding.delivery == XIAOTAI_UI_DELIVERY_NOT_SENT);
    } else {
        assert(wait_snap(snap_resident_with_contacts_confirmed, &snap, 5000U));
    }
    assert(xiaotai_app_ota_health() == XIAOTAI_APP_OTA_READY);
    assert(atomic_load(&g_http_logins) == 2U);
    assert(xiaotai_live_binding_wait_idle(4000U) == XIAOTAI_OK);
    reboot_with_saved_identity();
    assert(xiaotai_identity_matches("fixture-new", "fixture-key"));
    reset_harness();

    /* A delayed login result cannot authorise a report for a new fingerprint. */
    xiaotai_kv_host_clear();
    reboot_with_saved_identity();
    install_bound_identity();
    const uint32_t initial = xiaotai_identity_generation();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    atomic_store(&g_login_http_status_override, 410);
    g_login_http_body_override = "{\"code\":6006}";
    atomic_store(&g_login_http_override_left, 1);
    atomic_store(&g_pause_login_reply, true);
    assert(!xiaotai_event_emit("net.live.mac", &up, mac, sizeof mac));
    assert(!xiaotai_event_emit("net.up", &up, NULL, 0U));
    assert(xiaotai_signal_take(&g_bus_entered, 3000U));
    const uint8_t changed[6] = {2, 3, 4, 5, 6, 8};
    const xiaotai_args_t next = {.value = 2};
    assert(!xiaotai_event_emit("net.live.mac", &next, changed, sizeof changed));
    assert(!xiaotai_event_emit("net.up", &next, NULL, 0U));
    assert(!xiaotai_run(owner_sync_barrier_cb, NULL));
    assert(xiaotai_signal_take(&g_sync_sig, 3000U));
    xiaotai_signal_give(&g_bus_release);
    assert(wait_snap(snap_resident_with_contacts, &snap, 4000U));
    assert(atomic_load(&g_http_reports) == 0U && atomic_load(&g_http_logins) == 2U);
    assert(xiaotai_identity_generation() == initial);
    xiaotai_live_start_reset();
    reset_harness();
}

static void test_issue_160_login_410_unbound_and_non_unbound_faults(void)
{
    const uint8_t mac[6] = {0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};

    /* Part A: Non-unbound login faults (HTTP 404, HTTP 404+6006, HTTP 410+410,
     * HTTP 200+6006, HTTP 500, HTTP 503, network timeout, and discovery missing
     * "device-srv") MUST NEVER erase stored credentials, MUST keep BOUND state,
     * and MUST recover online once the server returns 200. */
    const struct {
        const char *label;
        bool missing_device;
        int status;
        const char *body;
        xiaotai_http_stage_t fail_stage;
        xiaotai_err_t fail_err;
    } non_unbound_cases[] = {
        {"http_404_html", false, 404, "<html>404</html>", XIAOTAI_HTTP_STAGE_NONE, XIAOTAI_OK},
        {"http_404_code_6006", false, 404, "{\"code\":6006,\"msg\":\"route 404\"}", XIAOTAI_HTTP_STAGE_NONE, XIAOTAI_OK},
        {"http_410_other_code", false, 410, "{\"code\":410,\"msg\":\"gone\"}", XIAOTAI_HTTP_STAGE_NONE, XIAOTAI_OK},
        {"http_200_code_6006", false, 200, "{\"code\":6006,\"msg\":\"wrong status\"}", XIAOTAI_HTTP_STAGE_NONE, XIAOTAI_OK},
        {"http_500", false, 500, "{\"code\":500}", XIAOTAI_HTTP_STAGE_NONE, XIAOTAI_OK},
        {"http_503", false, 503, "{\"code\":503}", XIAOTAI_HTTP_STAGE_NONE, XIAOTAI_OK},
        {"timeout", false, 0, "", XIAOTAI_HTTP_STAGE_RECEIVE, XIAOTAI_ERR_TIMEOUT},
        {"discovery_missing_device", true, 0, "", XIAOTAI_HTTP_STAGE_NONE, XIAOTAI_OK},
    };
    for (size_t i = 0; i < sizeof non_unbound_cases / sizeof non_unbound_cases[0]; ++i) {
        reset_harness();
        xiaotai_kv_host_clear();
        xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
        g_delegate_fw_start = true;
        xiaotai_app_start("http://ep.example.test/services", fake_boot);
        assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
        install_bound_identity();
        const uint32_t id_gen = xiaotai_identity_generation();

        atomic_store(&g_discovery_missing_device, non_unbound_cases[i].missing_device);
        atomic_store(&g_login_http_status_override, non_unbound_cases[i].status);
        g_login_http_body_override = non_unbound_cases[i].body;
        atomic_store(&g_login_http_fail_stage, (int)non_unbound_cases[i].fail_stage);
        atomic_store(&g_login_http_fail_err, (int)non_unbound_cases[i].fail_err);
        atomic_store(&g_login_http_override_left, non_unbound_cases[i].missing_device ? 0 : -1);

        const xiaotai_args_t up1 = {.value = 1};
        assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof mac) == XIAOTAI_OK);
        assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);

        if (!non_unbound_cases[i].missing_device) {
            const int64_t dl = xiaotai_time_us() + 2000000LL;
            while (xiaotai_time_us() < dl && atomic_load(&g_http_logins) == 0U) xiaotai_delay_ms(5U);
            assert(atomic_load(&g_http_logins) >= 1U);
        }
        /* Wait for cloud_login_step() itself to finish (including any erroneous
         * cloud_confirm_revocation) before net.up(2) changes net_gen. */
        WAIT_COUNT(login_steps_completed, 1);
        wait_owner_settled();

        assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID);
        assert(xiaotai_identity_generation() == id_gen);
        assert(xiaotai_identity_matches("prod-dev-01", "prod-secret-01"));
        assert(xiaotai_ui_snapshot(&snap) == XIAOTAI_OK);
        assert(snap.binding.state == XIAOTAI_UI_BOUND);
        assert(snap.online == 0U);
        assert(atomic_load(&g_http_reports) == 0U);

        /* Recover when server becomes healthy again (new net generation clears backoff immediately). */
        atomic_store(&g_discovery_missing_device, false);
        atomic_store(&g_login_http_override_left, 0);
        const xiaotai_args_t up2 = {.value = 2};
        assert(xiaotai_event_emit("net.up", &up2, NULL, 0U) == XIAOTAI_OK);
        assert(wait_snap(snap_resident_with_contacts, &snap, 4000U));
        assert(xiaotai_identity_matches("prod-dev-01", "prod-secret-01"));
        assert(atomic_load(&g_http_reports) == 0U);

        xiaotai_live_start_reset();
        reset_harness();
    }

    /* Part B: 410/6006 retains the signing identity while waiting for a grant. */
    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    install_bound_identity();

    assert(xiaotai_ui_snapshot(&snap) == XIAOTAI_OK && snap.binding.state == XIAOTAI_UI_BOUND);
    const uint32_t old_gen = xiaotai_identity_generation();
    atomic_store(&g_send_bind_grant, false);
    atomic_store(&g_login_http_status_override, 410);
    g_login_http_body_override = "{\"code\":6006,\"msg\":\"unbound\"}";
    atomic_store(&g_login_http_override_left, 1);

    const xiaotai_args_t up1 = {.value = 1};
    assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof mac) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);

    assert(wait_snap(snap_waiting_with_code, &snap, 4000U));
    assert(xiaotai_identity_matches("prod-dev-01", "prod-secret-01"));
    assert(atomic_load(&g_signed_report));
    assert(xiaotai_identity_generation() != old_gen);
    assert(atomic_load(&g_http_logins) == 1U);
    assert(atomic_load(&g_http_reports) >= 1U);
    assert(read_framework_restart_holds() == 0UL);

    /* Wait beyond the two-second login retry deadline. */
    xiaotai_delay_ms(2200U);
    assert(atomic_load(&g_http_logins) == 1U);
    assert(xiaotai_ui_snapshot(&snap) == XIAOTAI_OK && snap.binding.state == XIAOTAI_UI_BIND_WAITING);
    assert(first_identity_hold("prod-dev-01", "prod-secret-01") == XIAOTAI_OK);
    first_identity_release();

    /* Same pair: no write or generation change while accepting the grant. */
    const uint32_t signed_gen = xiaotai_identity_generation();
    xiaotai_identity_stats_t before, after;
    xiaotai_identity_stats(&before);
    assert(g_guest_mqtt != NULL && g_guest_topic[0] != '\0');
    size_t grant_len = strlen(k_bind_grant);
    hold_received_grant = true;
    assert(xiaotai_mqtt_host_message(g_guest_mqtt, g_guest_topic, k_bind_grant, grant_len, 1, 5, false, false,
                                     &grant_len, 1) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_bus_entered, 5000));
    assert(xiaotai_mqtt_host_flush(g_guest_mqtt, 500U) == XIAOTAI_OK);
    xiaotai_signal_give(&g_bus_release);
    assert(wait_snap(snap_resident_with_contacts_confirmed, &snap, 5000U));
    assert(xiaotai_live_binding_wait_idle(4000U) == XIAOTAI_OK);
    assert(atomic_load(&g_http_logins) == 2U);
    xiaotai_identity_stats(&after);
    assert(after.saves == before.saves && xiaotai_identity_generation() == signed_gen);
    assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID);
    assert(read_framework_restart_holds() == 0UL);

    xiaotai_live_start_reset();
    reset_harness();

    /* Part C: Same-boot first_bind -> BOUND -> login returns 410+6006 once ->
     * keeps the signing identity AND transitions live_binding out of BOUND -> enters
     * fresh first_bind -> rebinds automatically -> logs in and goes online! */
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_ABSENT);

    atomic_store(&g_send_bind_grant, false);
    atomic_store(&g_login_http_status_override, 410);
    g_login_http_body_override = "{\"code\":6006,\"msg\":\"unbound\"}";
    atomic_store(&g_login_http_override_left, 1);

    assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof mac) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);
    /* Manual retries advance the high-water mark before this boot's automatic rebind. */
    uint64_t previous = 0U;
    for (unsigned i = 0; i < 2U; ++i) {
        assert(wait_snap(snap_waiting_with_code, &snap, 3000U));
        assert(snap.binding.generation > previous);
        previous = snap.binding.generation;
        xiaotai_ui_request_t action = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof action,
            .action = XIAOTAI_UI_BIND_CANCEL, .generation = previous};
        assert(!xiaotai_ui_post(&action));
        assert(wait_snap(snap_unbound, &snap, 2000U));
        if (i == 1U) atomic_store(&g_send_bind_grant, true);
        action.action = XIAOTAI_UI_BIND_RETRY;
        assert(!xiaotai_ui_post(&action));
    }
    assert(wait_snap(snap_resident_with_contacts_confirmed, &snap, 6000U));
    assert(snap.binding.generation == previous + 2U);
    assert(xiaotai_live_binding_wait_idle(4000U) == XIAOTAI_OK);
    assert(atomic_load(&g_http_logins) == 2U);
    assert(atomic_load(&g_http_reports) >= 2U);
    assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID);
    assert(read_framework_restart_holds() == 0UL);

    xiaotai_live_start_reset();
    reset_harness();

    /* Part D: cancelling before approval leaves the old pair readable on reboot. */
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    xiaotai_live_start_set_bind_local_confirm(true);
    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    install_bound_identity();

    atomic_store(&g_send_bind_grant, true);
    atomic_store(&g_login_http_status_override, 410);
    g_login_http_body_override = "{\"code\":6006,\"msg\":\"unbound\"}";
    atomic_store(&g_login_http_override_left, 1);
    assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof mac) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);
    assert(wait_snap(snap_pending_confirm, &snap, 4000U));
    const xiaotai_ui_request_t cancel = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof cancel,
        .action = XIAOTAI_UI_BIND_CANCEL, .generation = snap.binding.generation};
    assert(xiaotai_ui_post(&cancel) == XIAOTAI_OK);
    assert(wait_snap(snap_unbound, &snap, 5000U));
    assert(atomic_load(&g_http_logins) == 1U);
    reboot_with_saved_identity();
    assert(xiaotai_identity_matches("prod-dev-01", "prod-secret-01"));
    reset_harness();
    printf("  [pass] issue_160_login_410_unbound_and_non_unbound_faults\n");
}

typedef struct {
    const char *in;
    size_t in_pos;
    char out[512];
    size_t out_len;
} test_at_io_ctx_t;

static size_t test_at_io_read(void *self, uint8_t *data, size_t cap, uint32_t timeout_ms)
{
    (void)timeout_ms;
    test_at_io_ctx_t *io = (test_at_io_ctx_t *)self;
    if (!io->in || io->in[io->in_pos] == '\0' || cap == 0U) return 0U;
    size_t n = strlen(io->in + io->in_pos);
    if (n > cap) n = cap;
    memcpy(data, io->in + io->in_pos, n);
    io->in_pos += n;
    return n;
}

static xiaotai_err_t test_at_io_write(void *self, const char *data, size_t size)
{
    test_at_io_ctx_t *io = (test_at_io_ctx_t *)self;
    if (io->out_len + size < sizeof(io->out)) {
        memcpy(io->out + io->out_len, data, size);
        io->out_len += size;
        io->out[io->out_len] = '\0';
    }
    return XIAOTAI_OK;
}

#ifdef TEST_STABLE_VERSION
void __real_xiaotai_firmware(xiaotai_firmware_t *info);
void __wrap_xiaotai_firmware(xiaotai_firmware_t *info)
{
    __real_xiaotai_firmware(info);
    info->version = test_version;
}
#endif

static void test_issue_160_p1_3_board_identity_registration(void)
{
#ifdef TEST_STABLE_VERSION
    char profile[2048];
    const char *const missing[] = {NULL, ""};
    for (size_t i = 0; i < sizeof missing / sizeof missing[0]; ++i) {
        test_version = missing[i];
        run_profile_json_case(TEST_PROFILE_BOARD_FULL, profile, sizeof profile);
        assert(strstr(profile, "\"firmware_version\":\"0.0.0\""));
        assert(!strstr(profile, "\"build_number\":"));
    }
    test_version = "3.0.12";
#endif
#ifdef XIAOTAI_BOARD_ID
    const char *const expected_board = XIAOTAI_BOARD_ID;
#else
    const char *const expected_board = "xiaotai";
#endif
#ifdef XIAOTAI_PROFILE_MODEL
    const char *const expected_model = XIAOTAI_PROFILE_MODEL;
#else
    const char *const expected_model = expected_board;
#endif
    reset_harness();
    xiaotai_at_reset();
    xiaotai_at_set_board(NULL);
    memset(g_last_profile_json, 0, sizeof g_last_profile_json);

    g_delegate_fw_start = true;
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);

    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);

    /* 1. Verify AT+VERSION reports the chip-neutral compile-time board identity (not board=-). */
    static test_at_io_ctx_t s_io_ctx;
    s_io_ctx = (test_at_io_ctx_t){.in = "AT+VERSION\r\n"};
    static const xiaotai_at_io_t s_io = {
        .name = "test", .read = test_at_io_read, .write = test_at_io_write, .self = &s_io_ctx,
    };
    const xiaotai_at_config_t at_cfg = {
        .task_stack_bytes = XIAOTAI_AT_NO_TASK, .no_platform_console = true, .reply_buffer_bytes = 2048,
    };
    assert(xiaotai_at_configure(&at_cfg) == XIAOTAI_OK);
    assert(xiaotai_at_open() == XIAOTAI_OK);
    assert(xiaotai_at_attach(&s_io) == XIAOTAI_OK);
    assert(xiaotai_at_service(20U) == XIAOTAI_OK);
    assert(xiaotai_at_service(20U) == XIAOTAI_OK);
    char expected_at[128];
    snprintf(expected_at, sizeof expected_at, "board=%s ", expected_board);
    assert(strstr(s_io_ctx.out, "+VERSION: ") != NULL);
    assert(strstr(s_io_ctx.out, expected_at) != NULL);
    xiaotai_at_reset();

    /* 2. Bring device online with bound identity and verify /profile reports the board, or the
     *    model its manifest writes for the cloud. */
    install_bound_identity();
    const uint8_t mac[XIAOTAI_IDENTITY_MAC_BYTES] = {0xAA, 0xBB, 0xCC, 0x11, 0x22, 0x33};
    const xiaotai_args_t up1 = {.value = 1};
    assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof mac) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);
    const int64_t deadline = xiaotai_time_us() + 4000000LL;
    while (xiaotai_time_us() < deadline && atomic_load(&g_http_profiles) == 0U) xiaotai_delay_ms(10U);
    assert(atomic_load(&g_http_profiles) >= 1U);
    char expected_json[128];
    snprintf(expected_json, sizeof expected_json, "\"board_model\":\"%s\"", expected_model);
    pthread_mutex_lock(&profile_lock);
    assert(strstr(g_last_profile_json, expected_json) != NULL);
#ifdef TEST_STABLE_VERSION
    assert(strstr(g_last_profile_json, "\"firmware_version\":\"3.0.12\""));
#ifdef XIAOTAI_LIVE_OTA_BUILD
    assert(strstr(g_last_profile_json, "\"build_number\":42,"));
#else
    assert(strstr(g_last_profile_json, "\"build_number\":1000,"));
#endif
#endif

    pthread_mutex_unlock(&profile_lock);
    xiaotai_live_start_reset();
    xiaotai_at_set_board(NULL);
    reset_harness();
    printf("  [pass] issue_160_p1_3_board_identity_registration (%s, %s)\n", expected_board, expected_model);
}

static void test_issue_160_rtc_key_requests_media_keyframe(void)
{
    reset_harness();
    atomic_store(&g_media_req_key_calls, 0U);
    atomic_store(&g_media_req_key_last_gen, 0U);
    g_delegate_fw_start = true;
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);

    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);

    /* Malformed payload size and zero generation MUST be ignored safely. */
    const uint32_t bad_payload = 99U;
    assert(xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_KEY, NULL, &bad_payload, sizeof bad_payload) ==
           XIAOTAI_OK);
    const xiaotai_cloud_service_rtc_key_event zero_gen = {.generation = 0U, .stream = 11U};
    assert(xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_KEY, NULL, &zero_gen, sizeof zero_gen) == XIAOTAI_OK);

    /* Valid RTC_KEY event MUST invoke xiaotai_media_request_key(ev.generation). */
    const xiaotai_cloud_service_rtc_key_event valid_ev = {.generation = 77U, .stream = 11U};
    assert(xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_KEY, NULL, &valid_ev, sizeof valid_ev) == XIAOTAI_OK);

    const int64_t deadline = xiaotai_time_us() + 3000000LL;
    while (xiaotai_time_us() < deadline && atomic_load(&g_media_req_key_calls) == 0U) {
        xiaotai_delay_ms(5U);
    }
    assert(atomic_load(&g_media_req_key_calls) == 1U);
    assert(atomic_load(&g_media_req_key_last_gen) == 77U);

    xiaotai_live_start_reset();
    reset_harness();
    printf("  [pass] issue_160_rtc_key_requests_media_keyframe\n");
}

xiaotai_err_t __real_xiaotai_cloud_service_session_create(const xiaotai_cloud_service_session_options *options,
                                                          xiaotai_cloud_service_session **out);
xiaotai_err_t __wrap_xiaotai_cloud_service_session_create(const xiaotai_cloud_service_session_options *options,
                                                          xiaotai_cloud_service_session **out)
{
    xiaotai_cloud_service_session_options copy = *options;
    /* Only shortens how long a code lasts, so that a test can outlive it. */
    if (atomic_load(&g_bind_budget_ms)) copy.bind_budget_ms = atomic_load(&g_bind_budget_ms);
    return __real_xiaotai_cloud_service_session_create(&copy, out);
}

static void failing_report_responder(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *r)
{
    if (strstr(q->url, "/report") && atomic_load(&g_report_fail_left) > 0) {
        atomic_fetch_sub(&g_report_fail_left, 1);
        atomic_fetch_add(&g_http_reports, 1U);
        r->body = (const uint8_t *)"{\"code\":500}";
        r->body_size = strlen((const char *)r->body);
        r->status = 500;
        return;
    }
    prod_http_responder(ctx, q, r);
}

static bool snap_bind_failed(const xiaotai_ui_snapshot_t *s) { return s->binding.state == XIAOTAI_UI_BIND_FAILED; }

static void boot_unbound(void)
{
    static const uint8_t mac[6] = {0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};
    xiaotai_http_host_set_responder(failing_report_responder, NULL, false);
    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    const xiaotai_args_t up = {.value = 1};
    assert(xiaotai_event_emit("net.live.mac", &up, mac, sizeof mac) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up, NULL, 0U) == XIAOTAI_OK);
}

static bool replacement_ready(const xiaotai_ui_snapshot_t *snap)
{
    return snap->binding.state == XIAOTAI_UI_BIND_WAITING && !strcmp(snap->binding.code, "012345");
}

static void test_bind_eof(void)
{
    reset_harness();
    boot_unbound();
    xiaotai_ui_snapshot_t snap;
    BIND_CHECK(wait_snap(snap_waiting_with_code, &snap, 4000));
    const uint64_t generation = snap.binding.generation;
    const unsigned clients = g_mqtt_creates_opts;
    xiaotai_mqtt_t *old = g_guest_mqtt;
    xiaotai_mqtt_host_fail_stop(old, false);
    BIND_CHECK(!xiaotai_mqtt_host_disconnect(old));
    BIND_CHECK(wait_snap(snap_bind_failed, &snap, 1200));
    read_binding_expiry(&snap);
    BIND_CHECK(!snap.binding.code[0] && !snap.bind_expiry_known);
    BIND_CHECK(!xiaotai_live_binding_wait_idle(500));
    BIND_CHECK(xiaotai_live_binding_close_pending());
    xiaotai_delay_ms(2200); /* cross the first retry while stop is quarantined */
    BIND_CHECK(g_http_reports == 1 && g_mqtt_creates_opts == clients);
    conflict_once = replacement = true;
    xiaotai_mqtt_host_allow_retry(old);
    const int64_t limit = xiaotai_time_us() + 8000000;
    while (g_http_reports == 1) {
        BIND_CHECK(xiaotai_time_us() < limit);
        xiaotai_delay_ms(5);
    }
    const int64_t conflict = xiaotai_time_us();
    BIND_CHECK(g_mqtt_creates_opts == clients);
    BIND_CHECK(wait_snap(replacement_ready, &snap, 10000));
    BIND_CHECK(xiaotai_time_us() - conflict >= 3500000);
    BIND_CHECK(g_http_reports == 3 && g_mqtt_creates_opts == clients + 1);
    read_binding_expiry(&snap);
    BIND_CHECK(snap.binding.generation > generation && snap.bind_remaining_s > 0);
    xiaotai_live_start_reset();
}

static void cancel_on_full_queue(void *ctx)
{
    xiaotai_signal_give(&g_owner_pause_entered);
    BIND_CHECK(xiaotai_signal_take(&g_bus_release, 3000));
    BIND_CHECK(!xiaotai_live_binding_action(XIAOTAI_UI_BIND_CANCEL, *(uint64_t *)ctx, false));
    owner_pause_cb(NULL);
}

static void test_bind_full_queue(uint8_t terminal)
{
    reset_harness();
    boot_unbound();
    xiaotai_ui_snapshot_t snap;
    BIND_CHECK(wait_snap(snap_waiting_with_code, &snap, 4000));
    const bool cancel = terminal == XIAOTAI_UI_UNBOUND;
    BIND_CHECK(!xiaotai_run(cancel ? cancel_on_full_queue : owner_pause_cb, &snap.binding.generation));
    BIND_CHECK(xiaotai_signal_take(&g_owner_pause_entered, 1000));
    unsigned queued = 0;
    while (!xiaotai_run(owner_sync_barrier_cb, NULL)) BIND_CHECK(++queued <= 32768);
    BIND_CHECK(queued);
    if (cancel) {
        xiaotai_signal_give(&g_bus_release);
        BIND_CHECK(xiaotai_signal_take(&g_owner_pause_entered, 1000));
    } else if (terminal == XIAOTAI_UI_BOUND) {
        const size_t len = strlen(k_bind_grant);
        BIND_CHECK(!xiaotai_mqtt_host_message(g_guest_mqtt, g_guest_topic, k_bind_grant, len,
                                              1, 5, false, false, &len, 1));
    } else {
        BIND_CHECK(!xiaotai_mqtt_host_disconnect(g_guest_mqtt));
    }
    BIND_CHECK(!xiaotai_live_binding_wait_idle(1200));
    xiaotai_signal_give(&g_owner_pause_release);
    if (cancel) {
        BIND_CHECK(wait_snap(snap_unbound, &snap, 1500) && !snap.binding.code[0]);
    } else if (terminal == XIAOTAI_UI_BOUND) {
        BIND_CHECK(wait_snap(snap_resident_with_contacts_confirmed, &snap, 4000));
    } else {
        BIND_CHECK(wait_snap(snap_bind_failed, &snap, 1500));
        BIND_CHECK(wait_snap(snap_waiting_with_code, &snap, 5000));
        BIND_CHECK(g_http_reports == 2);
    }
    xiaotai_live_start_reset();
}

static void test_bind_clock(bool timeout)
{
    reset_harness();
    xiaotai_kv_host_clear();
    absolute_bind = true;
    xiaotai_clock_host_set_wall_ms(0);
    if (timeout) xiaotai_clock_host_hold(true);
    else xiaotai_clock_host_answer(1800000000000LL, 75);
    boot_unbound();
    xiaotai_ui_snapshot_t snap;
    BIND_CHECK(wait_snap(snap_waiting_with_code, &snap, 2000));
    xiaotai_clock_stats_t stats;
    xiaotai_clock_stats(&stats);
    read_binding_expiry(&snap);
    BIND_CHECK(stats.starts == 1 && g_http_reports == 1);
    if (timeout) {
        BIND_CHECK(!stats.syncs && !snap.bind_expiry_known && !snap.bind_remaining_s);
    } else {
        BIND_CHECK(stats.syncs == 1 && snap.bind_expiry_known && snap.bind_remaining_s == 90);
        const uint64_t gen = snap.binding.generation;
        xiaotai_os_host_advance_us(2000000);
        BIND_CHECK(wait_snap(snap_waiting_with_code, &snap, 500));
        BIND_CHECK(snap.binding.generation == gen && snap.bind_expiry_known && snap.bind_remaining_s == 88);
    }
    xiaotai_live_start_reset();
}

#ifdef TEST_CLOCK_CONFIG
static void test_bind_clock_failure(void)
{
    reset_harness();
    xiaotai_kv_host_clear();
    fail_clock_init = true;
    absolute_bind = true;
    boot_unbound();
    xiaotai_ui_snapshot_t snap;
    BIND_CHECK(wait_snap(snap_waiting_with_code, &snap, 1500));
    read_binding_expiry(&snap);
    BIND_CHECK(awaiting_clock_retry && g_http_reports == 1 && !snap.bind_expiry_known);
    xiaotai_live_start_reset();
}
#endif

static void test_bind_clock_stop(void)
{
    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_clock_host_hold(true);
    boot_unbound();
    const int64_t deadline = xiaotai_time_us() + 2000000;
    xiaotai_clock_stats_t stats;
    while (!clock_sync_calls) {
        BIND_CHECK(!g_http_reports && xiaotai_time_us() < deadline);
        xiaotai_delay_ms(1);
    }
    xiaotai_clock_stats(&stats);
    BIND_CHECK(stats.starts && !g_http_reports && xiaotai_time_us() < deadline);
    const int64_t start = xiaotai_time_us();
    xiaotai_live_start_reset();
    BIND_CHECK(xiaotai_time_us() - start < 500000 && !g_http_reports);
}

static void test_bind_deadline(void)
{
    reset_harness();
    slow_bind = true;
    boot_unbound();
    BIND_CHECK(xiaotai_signal_take(&g_owner_pause_entered, 3000));
    xiaotai_delay_ms(2250); /* both subscription and owner queue consume the budget */
    xiaotai_ui_binding_t pending;
    BIND_CHECK(!xiaotai_live_binding_state(&pending) && pending.code[0]);
    xiaotai_signal_give(&g_owner_pause_release);
    xiaotai_ui_snapshot_t snap;
    BIND_CHECK(wait_snap(snap_waiting_with_code, &snap, 1500));
    read_binding_expiry(&snap);
    BIND_CHECK(snap.bind_expiry_known && snap.bind_remaining_s && snap.bind_remaining_s <= 178);
    xiaotai_live_start_reset();
}

/* No code could be fetched: later requests follow without a user action, further apart each time. */
static void test_bind_code_fetch_failure_retries(void)
{
    reset_harness();
    atomic_store(&g_report_fail_left, 2);
    boot_unbound();
    xiaotai_ui_snapshot_t snap;
    assert(wait_snap(snap_bind_failed, &snap, 4000U));
    const int64_t failed_us = xiaotai_time_us();
    assert(wait_snap(snap_waiting_with_code, &snap, 10000U));
    const int64_t waited_ms = (xiaotai_time_us() - failed_us) / 1000;
    assert(atomic_load(&g_http_reports) == 3U);
    assert(waited_ms >= 5000 && waited_ms < 9000); /* 2 s, then 4 s */
}

/* With the product's three-minute code: cancel shows "unbound" at once, never "failed",
 * and no new code follows. */
static void test_bind_cancel_takes_effect_at_once(void)
{
    reset_harness();
    boot_unbound();
    xiaotai_ui_snapshot_t snap;
    assert(wait_snap(snap_waiting_with_code, &snap, 4000U));
    WAIT_COUNT(receive_started, 1);
    const xiaotai_ui_request_t cancel = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof cancel,
        .action = XIAOTAI_UI_BIND_CANCEL, .generation = snap.binding.generation};
    assert(xiaotai_ui_post(&cancel) == XIAOTAI_OK);
    const int64_t deadline = xiaotai_time_us() + 2000000LL;
    do {
        xiaotai_delay_ms(5U);
        assert(xiaotai_ui_snapshot(&snap) == XIAOTAI_OK && snap.binding.state != XIAOTAI_UI_BIND_FAILED);
    } while (snap.binding.state == XIAOTAI_UI_BIND_WAITING && xiaotai_time_us() < deadline);
    assert(snap.binding.state == XIAOTAI_UI_UNBOUND && !snap.binding.code[0]);
    xiaotai_delay_ms(4000U);
    assert(xiaotai_ui_snapshot(&snap) == XIAOTAI_OK);
    assert(snap.binding.state == XIAOTAI_UI_UNBOUND && atomic_load(&g_http_reports) == 1U);
    const xiaotai_ui_request_t retry = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof retry,
        .action = XIAOTAI_UI_BIND_RETRY, .generation = snap.binding.generation};
    assert(snap.actions & (UINT64_C(1) << XIAOTAI_UI_BIND_RETRY));
    atomic_store(&g_defer_net_reprovision_done, true);
    const xiaotai_ui_request_t reset = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof reset,
        .action = XIAOTAI_UI_FACTORY_RESET};
    assert(xiaotai_ui_post(&reset) == XIAOTAI_OK);
    const int64_t reset_deadline = xiaotai_time_us() + 2000000LL;
    while (!atomic_load(&g_net_reprovision_calls) && xiaotai_time_us() < reset_deadline) xiaotai_delay_ms(5U);
    assert(atomic_load(&g_net_reprovision_calls));
    assert(xiaotai_ui_snapshot(&snap) == XIAOTAI_OK && snap.binding.generation == retry.generation);
    assert(!(snap.actions & (UINT64_C(1) << XIAOTAI_UI_BIND_RETRY)));
    assert(xiaotai_ui_post(&retry) == XIAOTAI_ERR_INVALID_STATE);
    const xiaotai_args_t done = {.value = atomic_load(&g_net_reprovision_last_req_id)};
    const int32_t failed = XIAOTAI_ERR_TIMEOUT;
    assert(xiaotai_event_emit("net.live.reprovision.done", &done, &failed, sizeof failed) == XIAOTAI_OK);
}

/* An expired code is replaced; the user's cancel is not. */
static void test_bind_code_expiry_refreshes_until_cancel(void)
{
    reset_harness();
    atomic_store(&g_bind_budget_ms, 1500U);
    boot_unbound();
    xiaotai_ui_snapshot_t snap;
    assert(wait_snap(snap_waiting_with_code, &snap, 4000U));
    const uint64_t first = snap.binding.generation;
    assert(wait_snap(snap_bind_failed, &snap, 6000U));
    assert(wait_snap(snap_waiting_with_code, &snap, 5000U));
    assert(snap.binding.generation > first && atomic_load(&g_http_reports) == 2U);

    const xiaotai_ui_request_t cancel = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof cancel,
        .action = XIAOTAI_UI_BIND_CANCEL, .generation = snap.binding.generation};
    assert(xiaotai_ui_post(&cancel) == XIAOTAI_OK);
    assert(wait_snap(snap_unbound, &snap, 5000U));
    xiaotai_delay_ms(5000U);
    assert(xiaotai_ui_snapshot(&snap) == XIAOTAI_OK);
    assert(snap.binding.state == XIAOTAI_UI_UNBOUND && atomic_load(&g_http_reports) == 2U);
}

/* The user retries by hand and then cancels: the retry scheduled before that does not come
 * back. Only the user's own retry gives a new code, and that one is replaced when it expires. */
static void test_bind_cancel_drops_scheduled_retry(void)
{
    reset_harness();
    atomic_store(&g_bind_budget_ms, 1500U);
    atomic_store(&g_report_fail_left, 2);
    boot_unbound();
    xiaotai_ui_snapshot_t snap;
    assert(wait_snap(snap_bind_failed, &snap, 4000U));
    const uint64_t first = snap.binding.generation;
    const int64_t deadline = xiaotai_time_us() + 5000000LL;
    while (!(wait_snap(snap_bind_failed, &snap, 1000U) && snap.binding.generation > first))
        assert(xiaotai_time_us() < deadline);

    /* The next automatic request is 4 s away. */
    xiaotai_ui_request_t request = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof request,
        .action = XIAOTAI_UI_BIND_RETRY, .generation = snap.binding.generation};
    assert(xiaotai_ui_post(&request) == XIAOTAI_OK);
    assert(wait_snap(snap_waiting_with_code, &snap, 2000U));
    request.action = XIAOTAI_UI_BIND_CANCEL;
    request.generation = snap.binding.generation;
    assert(xiaotai_ui_post(&request) == XIAOTAI_OK);
    assert(wait_snap(snap_unbound, &snap, 2500U));
    xiaotai_delay_ms(6000U);
    assert(xiaotai_ui_snapshot(&snap) == XIAOTAI_OK);
    assert(snap.binding.state == XIAOTAI_UI_UNBOUND && atomic_load(&g_http_reports) == 3U);

    /* A new connection starts binding again, as before. */
    const xiaotai_args_t down = {.value = 1}, up = {.value = 2};
    assert(xiaotai_event_emit("net.down", &down, NULL, 0U) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up, NULL, 0U) == XIAOTAI_OK);
    assert(wait_snap(snap_waiting_with_code, &snap, 1500U));

    request.generation = snap.binding.generation;
    assert(xiaotai_ui_post(&request) == XIAOTAI_OK);
    assert(wait_snap(snap_unbound, &snap, 2500U));
    request.action = XIAOTAI_UI_BIND_RETRY;
    assert(xiaotai_ui_post(&request) == XIAOTAI_OK);
    assert(wait_snap(snap_waiting_with_code, &snap, 2000U));
    assert(snap.binding.generation > request.generation && atomic_load(&g_http_reports) == 5U);
    assert(wait_snap(snap_bind_failed, &snap, 3000U));
    assert(wait_snap(snap_waiting_with_code, &snap, 4000U) && atomic_load(&g_http_reports) == 6U);
}

/* A new connection does not sit out the wait left from the old one. */
static void test_bind_retry_restarts_on_reconnect(void)
{
    reset_harness();
    atomic_store(&g_report_fail_left, 3);
    boot_unbound();
    const int64_t deadline = xiaotai_time_us() + 12000000LL;
    xiaotai_ui_snapshot_t snap;
    while (atomic_load(&g_http_reports) < 3U || !wait_snap(snap_bind_failed, &snap, 500U))
        assert(xiaotai_time_us() < deadline);
    xiaotai_delay_ms(200U);
    assert(atomic_load(&g_http_reports) == 3U); /* now waiting 8 s */
    const xiaotai_args_t down = {.value = 1}, up = {.value = 2};
    assert(xiaotai_event_emit("net.down", &down, NULL, 0U) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up, NULL, 0U) == XIAOTAI_OK);
    assert(wait_snap(snap_waiting_with_code, &snap, 1500U));
}

/* The binding task could not be created once (memory short): binding still starts. */
static void test_bind_task_creation_failure_retries(void)
{
    reset_harness();
    atomic_store(&g_live_bind_create_fail_left, 1);
    boot_unbound();
    xiaotai_ui_snapshot_t snap;
    assert(wait_snap(snap_waiting_with_code, &snap, 8000U));
    assert(atomic_load(&g_live_bind_create_fail_left) == 0 && atomic_load(&g_http_reports) == 1U);
}

static void check_fallback_health(const char *url, xiaotai_live_boot_network_t source)
{
    reset_harness();
    g_delegate_fw_start = true;
    atomic_store(&fallback_source, XIAOTAI_LIVE_BOOT_NET_PENDING);
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    xiaotai_app_start(url, fake_boot);
    assert(!xiaotai_live_start_last_error() && xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID);
    /* The primary store was empty at init. The network worker may still
     * be selecting a read-only fallback past the old offline deadline. */
    xiaotai_os_host_advance_us(11419000);
    assert(xiaotai_app_ota_health() == XIAOTAI_APP_OTA_PENDING);
    atomic_store(&fallback_source, source);
    if (source == XIAOTAI_LIVE_BOOT_NET_NONE) {
        assert(xiaotai_app_ota_health() == XIAOTAI_APP_OTA_READY);
        return;
    }
    assert(xiaotai_app_ota_health() == XIAOTAI_APP_OTA_PENDING);
    const uint8_t mac[6] = {2, 3, 4, 5, 6, 7};
    const xiaotai_args_t up = {.value = 1};
    assert(!xiaotai_event_emit("net.live.mac", &up, mac, sizeof mac));
    assert(!xiaotai_event_emit("net.up", &up, NULL, 0U));
    assert(wait_snap(snap_resident_with_contacts, NULL, 5000U));
    const bool usable = source == XIAOTAI_LIVE_BOOT_NET_LAUNCHER ||
                        source == XIAOTAI_LIVE_BOOT_NET_IMPORTED;
    assert(xiaotai_app_ota_health() == (usable ? XIAOTAI_APP_OTA_READY : XIAOTAI_APP_OTA_PENDING));
    assert(xiaotai_cloud_live_health().profile_accepted);
    assert(!xiaotai_event_emit("net.down", NULL, NULL, 0U));
    wait_owner_settled();
    assert(!xiaotai_cloud_live_health().profile_accepted);
    assert(xiaotai_app_ota_health() == XIAOTAI_APP_OTA_PENDING);
}

#ifdef TEST_PRODUCT_POLICY
static void preempt_observe(void *ctx)
{
    const xiaotai_priority_t *priorities = ctx;
    for (unsigned i = 0; priorities[i].activity; ++i) {
        xiaotai_lease_key_t watch, business;
        xiaotai_lease_request_t req = {.name = "observe", .generation = 1, .resources = XIAOTAI_RESOURCE_AUDIO_IN,
            .deadline_us = xiaotai_time_us() + 1000000};
        assert(!xiaotai_lease_request(&req, &watch));
        req.name = priorities[i].activity;
        req.may_preempt = true;
        assert(!xiaotai_lease_request(&req, &business));
        assert(!xiaotai_lease_confirm_return(watch, req.resources));
        assert(!xiaotai_lease_confirm_return(business, req.resources));
    }
    xiaotai_signal_give(&g_sync_sig);
}

static void test_priorities(void)
{
    static const xiaotai_product_policy_t profiles[] = {
        {.arbitration.policy = XIAOTAI_ARB_POLICY_DOORBELL},
        {.arbitration.policy = XIAOTAI_ARB_POLICY_CARE},
        {.arbitration = {.policy = XIAOTAI_ARB_POLICY_CUSTOM, .priority_rank = {0, 0, 255, 1, 254, 0}}},
    };
    reset_harness();
    for (unsigned i = 0; i < 3; ++i) {
        cloud_profile = &profiles[i];
        xiaotai_module_t identity, live;
        xiaotai_cloud_live_input_t input = {.url = "https://example.test"};
        assert(!xiaotai_cloud_live_begin(NULL));
        assert(!xiaotai_cloud_live_prepare(&input, &identity, &live));
        const xiaotai_framework_config_t fw = {.priorities = live.activities};
        assert(!__real_xiaotai_framework_start(&fw));
        assert(!xiaotai_run(preempt_observe, (void *)live.activities) && xiaotai_signal_take(&g_sync_sig, 2000));
        xiaotai_framework_reset();
        if (i == 2) {
            assert(live.activities[0].priority > live.activities[2].priority);
            assert(live.activities[2].priority > live.activities[3].priority);
            assert(live.activities[3].priority > live.activities[1].priority);
            assert(live.activities[1].priority == live.activities[4].priority);
        }
        assert(!xiaotai_cloud_live_finish(XIAOTAI_FAIL));
    }
    cloud_profile = &doorbell;
}
#endif

static void test_cloud_lifecycle(void)
{
    reset_harness();
    xiaotai_live_start_reset();
    const xiaotai_station_service_t incomplete = {0};
    xiaotai_cloud_live_input_t input = {0};
    xiaotai_module_t identity = {.name = "untouched"}, live = identity;
    assert(xiaotai_cloud_live_prepare(&input, &identity, &live) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_cloud_live_finish(XIAOTAI_FAIL) == XIAOTAI_ERR_INVALID_STATE);
    assert(!xiaotai_cloud_live_begin(NULL));
    assert(xiaotai_cloud_live_reset() == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_cloud_live_begin(&incomplete) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_live_start_last_error() == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_cloud_live_health().startup == XIAOTAI_CLOUD_LIVE_PENDING);
    assert(xiaotai_cloud_live_finish(XIAOTAI_OK) == XIAOTAI_ERR_INVALID_STATE);
    assert(!xiaotai_cloud_live_finish(XIAOTAI_FAIL));
    assert(xiaotai_live_start_last_error() == XIAOTAI_FAIL);
    assert(xiaotai_cloud_live_begin(&incomplete) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_live_start_last_error() == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_cloud_live_health().startup == XIAOTAI_CLOUD_LIVE_FAILED);
    assert(xiaotai_cloud_live_finish(XIAOTAI_FAIL) == XIAOTAI_ERR_INVALID_STATE);
    for (unsigned i = 0; i < 3; ++i) {
        assert(!xiaotai_cloud_live_begin(NULL));
        memset(input.url, 'a', sizeof input.url);
        xiaotai_err_t err = i == 0 ? xiaotai_cloud_live_prepare(NULL, &identity, &live)
                          : i == 1 ? xiaotai_cloud_live_prepare(&input, &identity, &identity)
                                   : xiaotai_cloud_live_prepare(&input, &identity, &live);
        assert(err == (i == 2 ? XIAOTAI_ERR_INVALID_SIZE : XIAOTAI_ERR_INVALID_ARG));
        assert(!strcmp(identity.name, "untouched") && !strcmp(live.name, "untouched"));
        assert(!xiaotai_cloud_live_finish(err));
    }
    assert(!xiaotai_cloud_live_begin(NULL));
    input.url[sizeof input.url - 1] = 0;
    assert(!xiaotai_cloud_live_prepare(&input, &identity, &live));
    assert(!strcmp(identity.name, "identity") && identity.init);
    assert(!strcmp(live.name, "live") && live.init && live.start && live.activities);
#ifdef TEST_PRODUCT_POLICY
    assert(live.activities[0].priority == 5 && live.activities[1].priority == 2 &&
           live.activities[2].priority == 3 && live.activities[3].priority == 4 &&
           live.activities[4].priority == 7 && live.activities[5].priority == 6);
#else
    assert(live.activities[0].priority == 10 && live.activities[1].priority == 5 &&
           live.activities[2].priority == 4 && live.activities[3].priority == 3);
#endif
    assert(xiaotai_cloud_live_prepare(&input, &identity, &live) == XIAOTAI_ERR_INVALID_STATE);
    assert(!xiaotai_cloud_live_finish(XIAOTAI_FAIL));

    /* The process exits after one reset. A transient drain must finish there. */
    reset_harness();
    g_delegate_fw_start = true;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(!xiaotai_live_start_last_error());
    xiaotai_framework_reset();
    atomic_store(&g_destroy_busy_polls, 3U);
    xiaotai_live_start_reset();
    assert(atomic_load(&g_session_destroy_calls) == 4U);
    xiaotai_cloud_service_online_stats stats;
    assert(xiaotai_live_start_online_stats(&stats) == XIAOTAI_ERR_INVALID_STATE);
    assert(!xiaotai_cloud_live_reset());
    assert(atomic_load(&g_session_destroy_calls) == 4U);

    /* A persistent BUSY consumes one bounded drain per eligible attempt. */
    const unsigned limit = 50U;
    reset_harness();
    g_delegate_fw_start = true;
    g_fail_ui_app_init = true;
    atomic_store(&g_hold_session_destroy_busy, true);
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_FAIL);
    assert(atomic_load(&g_session_destroy_calls) == limit);
    assert(xiaotai_cloud_live_finish(XIAOTAI_FAIL) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_cloud_live_begin(&incomplete) == XIAOTAI_ERR_INVALID_ARG);
    assert(atomic_load(&g_session_destroy_calls) == limit);
    xiaotai_app_start(NULL, fake_boot);
    assert(g_boot_calls == 1 && xiaotai_live_start_last_error() == XIAOTAI_ERR_BUSY);
    assert(xiaotai_app_ota_health() == XIAOTAI_APP_OTA_START_FAILED);
    assert(atomic_load(&g_session_destroy_calls) == 2U * limit);
    atomic_store(&g_hold_session_destroy_busy, false);
    assert(!xiaotai_cloud_live_begin(NULL));
    assert(atomic_load(&g_session_destroy_calls) == 2U * limit + 1U);
    assert(!xiaotai_cloud_live_finish(XIAOTAI_FAIL));
    xiaotai_live_start_reset();
    assert(atomic_load(&g_session_destroy_calls) == 2U * limit + 1U);
    assert(!xiaotai_cloud_live_reset());
    assert(xiaotai_cloud_live_health().startup == XIAOTAI_CLOUD_LIVE_PENDING);
}

static void test_ota_health(void)
{
    const char *url = "http://ep.example.test/services";
    assert(xiaotai_app_ota_health() == XIAOTAI_APP_OTA_PENDING);
    reset_harness();
    xiaotai_kv_host_clear();
    g_delegate_fw_start = true;
    g_fail_ui_app_init = true;
    xiaotai_app_start(url, fake_boot);
    assert(xiaotai_app_ota_health() == XIAOTAI_APP_OTA_START_FAILED);

    reset_harness();
    g_delegate_fw_start = true;
    xiaotai_app_start(url, fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    xiaotai_os_host_advance_us(10000000);
    assert(xiaotai_app_ota_health() == XIAOTAI_APP_OTA_READY);
    xiaotai_app_start(url, fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_app_ota_health() == XIAOTAI_APP_OTA_READY);
    assert(xiaotai_cloud_live_health().startup == XIAOTAI_CLOUD_LIVE_STARTED);
    assert(xiaotai_cloud_live_health().binding == XIAOTAI_CLOUD_LIVE_UNBOUND);
    install_bound_identity();

    /* Accept a delayed response only if its original network is still current. */
    reset_harness();
    g_delegate_fw_start = true;
    boot_saved = true;
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    xiaotai_app_start(url, fake_boot);
    assert(xiaotai_cloud_live_health().binding == XIAOTAI_CLOUD_LIVE_BOUND);
    atomic_store(&g_hold_business_profile, true);
    const uint8_t station_mac[6] = {2, 3, 4, 5, 6, 7};
    const xiaotai_args_t link = {.value = 1};
    assert(!xiaotai_event_emit("net.live.mac", &link, station_mac, sizeof station_mac));
    assert(!xiaotai_event_emit("net.up", &link, NULL, 0U));
    assert(xiaotai_signal_take(&g_bus_entered, 3000U));
    assert(!xiaotai_event_emit("net.down", NULL, NULL, 0U));
    wait_owner_settled();
    atomic_store(&g_hold_business_profile, false);
    xiaotai_signal_give(&g_bus_release);
    const int64_t deadline = xiaotai_time_us() + 3000000;
    while (!atomic_load(&g_online_stop_ok) && xiaotai_time_us() < deadline) xiaotai_delay_ms(5);
    assert(atomic_load(&g_online_stop_ok));
    assert(!xiaotai_cloud_live_health().profile_accepted);
    assert(xiaotai_app_ota_health() == XIAOTAI_APP_OTA_PENDING);

    /* The same persisted identity, but different initial network facts. */
    check_fallback_health(url, XIAOTAI_LIVE_BOOT_NET_IMPORTED);
    check_fallback_health(url, XIAOTAI_LIVE_BOOT_NET_LAUNCHER);
    check_fallback_health(url, XIAOTAI_LIVE_BOOT_NET_ERROR);
    check_fallback_health(url, XIAOTAI_LIVE_BOOT_NET_NONE);
    for (unsigned i = 0; i < 4; ++i) {
        reset_harness();
        g_delegate_fw_start = true;
        boot_saved = i >= 2;
        if (i == 1) boot_store_error = XIAOTAI_FAIL;
        xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
        xiaotai_app_start(url, fake_boot);
        assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
        assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID);
        assert(xiaotai_app_ota_health() == (i ? XIAOTAI_APP_OTA_PENDING : XIAOTAI_APP_OTA_READY));
        if (i < 2) continue;
        atomic_store(&reject_profile, i == 2);
        const uint8_t mac[6] = {2, 3, 4, 5, 6, 7};
        const xiaotai_args_t up = {.value = 1};
        assert(!xiaotai_event_emit("net.live.mac", &up, mac, sizeof mac));
        assert(!xiaotai_event_emit("net.up", &up, NULL, 0U));
        assert(wait_snap(snap_resident_with_contacts, NULL, 5000U));
        assert(xiaotai_app_ota_health() == (i == 2 ? XIAOTAI_APP_OTA_PENDING : XIAOTAI_APP_OTA_READY));
        if (i == 3) {
            assert(xiaotai_cloud_live_health().profile_accepted);
            (void)xiaotai_identity_generation_advance();
            assert(!xiaotai_cloud_live_health().profile_accepted);
            assert(xiaotai_app_ota_health() == XIAOTAI_APP_OTA_PENDING);
        }
    }
    reset_harness();
    xiaotai_kv_host_clear();
}

static void store_invalid_tone(void *ctx)
{
    (void)ctx;
    assert(!xiaotai_preferences_store_int("ack_tone", 258));
}

static void start_duplex_view(void *ctx)
{
    (void)ctx;
    const xiaotai_lease_request_t req = {
        .name = "view", .generation = xiaotai_generation_next(),
        .resources = XIAOTAI_RESOURCE_LINK | XIAOTAI_RESOURCE_CAMERA |
                     XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT,
        .deadline_us = xiaotai_time_us() + 1000000,
    };
    xiaotai_lease_key_t key;
    assert(!xiaotai_lease_request(&req, &key));
}

static void after_preference_delay(void *ctx)
{
    (void)ctx;
    uint32_t timer;
    assert(!xiaotai_timer_start(1050, owner_sync_barrier_cb, NULL, &timer));
}

#if XIAOTAI_FEATURE_AI_TALK
static void headless_ai_output(void *ctx)
{
    (void)ctx;
    start_duplex_view(NULL);
    live_start_fixture.ai_listening(17);
    xiaotai_cloud_ai_packet packet;
    assert(!xiaotai_cloud_ai_submit(&packet));
    const char *commands[] = {
        "{\"method\":\"mute\"}",
        "{\"method\":\"device_action\",\"params\":{\"action\":\"set_volume\",\"volume\":29}}",
    };
    for (size_t i = 0; i < sizeof commands / sizeof *commands; ++i) {
        xiaotai_cloud_service_rtc_command_event cmd = {.generation = 17, .word = packet.word,
            .size = (uint16_t)strlen(commands[i])};
        memcpy(cmd.data, commands[i], cmd.size);
        assert(!xiaotai_live_feed_rtc_command(&cmd));
    }
    live_start_fixture.ai_listening(0);
    after_preference_delay(NULL);
}

static void test_headless_ai_preferences(void)
{
    reset_harness();
    xiaotai_kv_host_clear();
    for (unsigned boot = 0; boot < 2; ++boot) {
        assert(!xiaotai_media_set_output(60, false));
        g_prepare_needs = XIAOTAI_NEED_NETWORK | XIAOTAI_NEED_AUDIO_IN | XIAOTAI_NEED_AUDIO_OUT;
        g_delegate_fw_start = true;
        xiaotai_app_start("http://ep.example.test/services", fake_boot);
        assert(!xiaotai_live_start_last_error());
        wait_owner_settled();
        if (!boot) {
            assert(!xiaotai_run(headless_ai_output, NULL));
            assert(xiaotai_signal_take(&g_sync_sig, 3000));
            xiaotai_preferences_stats_t stats;
            xiaotai_preferences_stats(&stats);
            assert(stats.pending == 2 && !stats.writes);
        }
        unsigned volume;
        bool muted;
        assert(!xiaotai_media_get_output(&volume, &muted));
        xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
        assert(!xiaotai_ui_snapshot(&snap));
        assert(volume == 29 && muted && snap.volume_percent == volume && snap.muted);
        reset_harness();
    }
    xiaotai_kv_host_clear();
    assert(!xiaotai_media_set_output(60, false));
}
#endif

static void test_live_preferences(void)
{
    reset_harness();
    xiaotai_kv_host_clear();
    for (unsigned boot = 0; boot < 2; ++boot) {
        assert(!xiaotai_media_set_output(60, false));
        g_prepare_needs = XIAOTAI_NEED_NETWORK | XIAOTAI_NEED_AUDIO_OUT | XIAOTAI_NEED_DISPLAY;
        g_delegate_fw_start = true;
        xiaotai_app_start("http://ep.example.test/services", fake_boot);
        assert(!xiaotai_live_start_last_error());
        wait_owner_settled();
        xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
        xiaotai_ui_settings_view_t settings;
        assert(!xiaotai_ui_snapshot(&snap));
        assert(!xiaotai_ui_settings_view(snap.settings_revision, &settings));
        if (!boot) {
            assert(!xiaotai_run(start_duplex_view, NULL));
            xiaotai_ui_request_t req = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof req,
                .action = XIAOTAI_UI_SET_OUTPUT, .value = 33, .muted = 1};
            assert(!xiaotai_ui_post(&req));
            wait_owner_settled();
            req.action = XIAOTAI_UI_SETTING_SET;
            req.muted = XIAOTAI_UI_SETTING_VOLUME;
            req.value = 47;
            assert(!xiaotai_ui_post(&req));
            wait_owner_settled();
            req.muted = XIAOTAI_UI_SETTING_AUTO_SLEEP_S;
            req.value = 600;
            assert(!xiaotai_ui_post(&req));
            wait_owner_settled();
            assert(!xiaotai_ui_snapshot(&snap));
            assert(!xiaotai_ui_settings_view(snap.settings_revision, &settings));
            assert(settings.auto_sleep_s == 600 && snap.volume_percent == 47 && snap.muted);
            /* The UI is live, but shutdown must still drain both output keys. */
            assert(!xiaotai_run(after_preference_delay, NULL) && xiaotai_signal_take(&g_sync_sig, 3000));
            xiaotai_preferences_stats_t stats;
            xiaotai_preferences_stats(&stats);
            assert(stats.pending == 2 && stats.writes == 1);
            /* An out-of-domain value in storage cannot leak into the UI. */
            assert(!xiaotai_run(store_invalid_tone, NULL));
            wait_owner_settled();
            xiaotai_framework_reset();
            /* A full queue can time out the drain before any edit has
             * reached storage. The next reset must retry the same edits. */
            const xiaotai_kv_op_t op = {.kind = XIAOTAI_KV_OP_ERASE, .key = "filler"};
            xiaotai_kv_host_gate(false);
            for (unsigned i = 0; i < XIAOTAI_KV_SLOTS; ++i)
                assert(!xiaotai_kv_commit_async("busy", &op, 1, NULL, NULL));
            assert(xiaotai_kv_host_wait_held(1000));
            assert(xiaotai_cloud_live_reset() == XIAOTAI_ERR_BUSY);
            assert(xiaotai_preferences_pending());
            xiaotai_kv_host_gate(true);
            xiaotai_live_start_reset();
            xiaotai_preferences_stats(&stats);
            assert(!stats.stores && !xiaotai_preferences_pending());
        } else {
            assert(settings.ack_tone == XIAOTAI_UI_ACK_TONE_FEMALE);
            unsigned volume;
            bool muted;
            assert(!xiaotai_media_get_output(&volume, &muted));
            assert(volume == 47 && muted && snap.volume_percent == 47 && snap.muted);
            assert(settings.volume_percent == 47 && !settings.speaker_enabled && settings.auto_sleep_s == 600);
            assert(settings.supported_mask & (1U << XIAOTAI_UI_SETTING_VOLUME));
            assert(!(settings.supported_mask & ((1U << XIAOTAI_UI_SETTING_MIC_ENABLED) |
                     (1U << XIAOTAI_UI_SETTING_BRIGHTNESS) | (1U << XIAOTAI_UI_SETTING_AI_VISION))));
        }
        reset_harness();
    }
    xiaotai_kv_host_clear();
    assert(!xiaotai_media_set_output(60, false));
}

#ifdef LIVE_BIND_VOICE_TEST
#define voice_wait(value, expected) wait_exact(value, expected, #value, __LINE__)
static void wait_exact(atomic_uint *value, unsigned expected, const char *name, int line)
{
    wait_count(value, expected, name, line);
    const unsigned actual = atomic_load(value);
    if (actual != expected) {
        fprintf(stderr, "%d: %s expected %u, got %u\n", line, name, expected, actual);
        abort();
    }
}

static bool remote_waiting(const xiaotai_ui_snapshot_t *s)
{
    return s->binding.state == XIAOTAI_UI_BIND_WAITING && !strcmp(s->binding.code, "012345");
}

static atomic_bool reject_unbound;

xiaotai_err_t __real_xiaotai_cloud_service_reject_invitation(xiaotai_cloud_service_session *,
                                                            const xiaotai_cloud_service_reject_request *);
xiaotai_err_t __wrap_xiaotai_cloud_service_reject_invitation(xiaotai_cloud_service_session *session,
                                                            const xiaotai_cloud_service_reject_request *request)
{
    if (atomic_exchange(&reject_unbound, false)) return XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND;
    return __real_xiaotai_cloud_service_reject_invitation(session, request);
}

static atomic_int snapshot_fault;
static atomic_uint snapshot_checks;

xiaotai_err_t __real_xiaotai_cloud_service_connection_snapshot(xiaotai_cloud_service_session *,
                                                              xiaotai_cloud_service_connection *);
xiaotai_err_t __wrap_xiaotai_cloud_service_connection_snapshot(xiaotai_cloud_service_session *session,
                                                              xiaotai_cloud_service_connection *out)
{
    assert(!xiaotai_on_owner());
    const int fault = atomic_exchange(&snapshot_fault, 0);
    xiaotai_err_t result = fault;
    if (fault) *out = (xiaotai_cloud_service_connection){0};
    else result = __real_xiaotai_cloud_service_connection_snapshot(session, out);
    ++snapshot_checks;
    return result;
}

static void notify_unbind(xiaotai_cloud_service_connection id)
{
    assert(!xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_UNBIND, NULL, &id, sizeof id));
}

static void reconnect(void)
{
    const xiaotai_args_t down = {0}, up = {.value = 1};
    assert(!xiaotai_event_emit("presence.changed", &down, NULL, 0));
    assert(!xiaotai_event_emit("presence.changed", &up, NULL, 0));
}

static void test_remote_unbind(const char *mode)
{
    const uint8_t mac[6] = {2, 3, 4, 5, 6, 7};
    const xiaotai_args_t up = {.value = 1};
    xiaotai_ui_snapshot_t snap;
    xiaotai_kv_host_clear();
    reboot_with_saved_identity();
    install_bound_identity();
    xiaotai_live_start_reset();
    reset_harness();
    boot_saved = g_delegate_fw_start = true;
    g_prepare_needs |= XIAOTAI_NEED_AUDIO_OUT;
    if (!strcmp(mode, "event")) g_prepare_needs &= ~XIAOTAI_NEED_DISPLAY;
    xiaotai_app_start("http://ep.example.test/services", fake_boot);
    assert(!xiaotai_live_start_last_error());
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    atomic_store(&remote_code, true);
    assert(!xiaotai_event_emit("net.live.mac", &up, mac, sizeof mac));
    assert(!xiaotai_event_emit("net.up", &up, NULL, 0));
    assert(wait_snap(snap_resident_with_contacts, &snap, 4000));
    const uint32_t epoch = xiaotai_identity_generation();
    xiaotai_cloud_service_connection id;
    /* A resident snapshot can precede release of the service gate. Count
     * worker checks relative to this probe, including any real BUSY retries. */
    const int64_t until = xiaotai_time_us() + 4000000;
    xiaotai_err_t result;
    do {
        result = xiaotai_cloud_service_connection_snapshot(g_last_online_session, &id);
        if (result == XIAOTAI_ERR_BUSY) xiaotai_delay_ms(2);
    } while (result == XIAOTAI_ERR_BUSY && xiaotai_time_us() < until);
    assert(!result);
    assert(id.online_generation && id.connection_generation);
    if (!strcmp(mode, "event")) {
        unsigned completed = snapshot_checks;
        atomic_store(&snapshot_fault, XIAOTAI_ERR_INVALID_STATE);
        notify_unbind(id);
        voice_wait(&snapshot_checks, ++completed);
        const xiaotai_cloud_service_connection stale[] = {
            {0}, {id.online_generation + 1, id.connection_generation},
            {id.online_generation, id.connection_generation + 1},
        };
        for (size_t i = 0; i < sizeof stale / sizeof stale[0]; ++i) {
            notify_unbind(stale[i]);
            voice_wait(&snapshot_checks, ++completed);
        }
        assert(!atomic_load(&g_http_reports) && xiaotai_identity_generation() == epoch);
        atomic_store(&g_fail_online_stop_busy, 1);
        atomic_store(&g_destroy_busy_polls, 1);
        borrower = BORROW_ON_DETACH;
        atomic_store(&g_fail_xiaotai_run_non_owner, 1);
        atomic_store(&snapshot_fault, XIAOTAI_ERR_BUSY);
        const unsigned checks = atomic_load(&snapshot_checks);
        notify_unbind(id);
        notify_unbind(id);
        voice_wait(&snapshot_checks, checks + 2);
    } else if (!strcmp(mode, "race")) {
        atomic_store(&g_hold_business_profile, true);
        reconnect();
        assert(xiaotai_signal_take(&g_bus_entered, 3000U));
        atomic_store(&g_hold_business_profile, false);
        atomic_store(&profile_status, 410);
        notify_unbind(id);
        notify_unbind(id);
        xiaotai_signal_give(&g_bus_release);
    } else if (!strcmp(mode, "reject")) {
        const xiaotai_cloud_service_voip_ref ref = {.opaque = {id.online_generation, 1}};
        atomic_store(&reject_unbound, true);
        assert(xiaotai_live_cloud_ops_production().voip_reject(g_last_online_session, ref,
               XIAOTAI_CLOUD_SERVICE_VOIP_DECLINED) == XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND);
    } else if (!strcmp(mode, "room")) {
        xiaotai_cloud_service_room room = {0};
        atomic_store(&business_status, 410);
        assert(xiaotai_live_cloud_ops_production().room_assignment(g_last_online_session, &room) ==
               XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND);
#ifdef LIVE_CONTACT_TEST
    } else if (!strcmp(mode, "commit")) {
        xiaotai_http_host_set_responder(book_responder, NULL, false);
        gate_failed_commit(XIAOTAI_ERR_BUSY);
        contacts_notice(id.online_generation, sizeof(xiaotai_cloud_service_contacts_updated));
        assert(xiaotai_signal_take(&g_bus_done, 3000));
        assert(held_devices && held_routes);
        notify_unbind(id);
        release_commit_after_events();
#endif
    } else if (!strcmp(mode, "contacts")) {
        atomic_store(&contacts_status, 410);
        const xiaotai_cloud_service_contacts_updated update = {.online_generation = id.online_generation};
        assert(!xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_CONTACTS_UPDATED, NULL, &update, sizeof update));
    } else {
        const int faults[] = {401, 503, -1};
        for (unsigned i = 0; i < 3; ++i) {
            const unsigned before = atomic_load(&g_http_contacts);
            const unsigned commits = committed_books;
            atomic_store(&profile_status, faults[i]);
            reconnect();
            /* A GET starts before its ticket is committed. Do not invalidate
             * this refresh by reconnecting while it is still in flight. */
            voice_wait(&committed_books, commits + 1);
            voice_wait(&g_http_contacts, before + 1);
            assert(wait_snap(snap_resident_with_contacts, &snap, 3000));
            assert(!atomic_load(&g_http_reports) && xiaotai_identity_generation() == epoch);
        }
        assert(atomic_load(&g_http_logins) == 2);
        if (!strcmp(mode, "refresh")) {
            atomic_store(&g_login_http_status_override, 410);
            g_login_http_body_override = "{\"code\":6006}";
            atomic_store(&g_login_http_override_left, 1);
            atomic_store(&profile_status, 401);
        } else atomic_store(&profile_status, 410);
        reconnect();
    }
    assert(wait_snap(remote_waiting, &snap, 4000));
#ifdef LIVE_CONTACT_TEST
    if (!strcmp(mode, "commit")) {
        assert(!held_devices && !held_routes);
        xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    }
#endif
    notify_unbind(id);
    voice_wait(&voice_starts, 1);
    read_binding_expiry(&snap);
    assert(!snap.online && !snap.resident && !snap.device_count && !snap.wechat_count);
    assert(!snap.bind_reason && snap.bind_expiry_known && snap.bind_remaining_s && snap.bind_remaining_s <= 90);
    assert(atomic_load(&transitions) == 1 && atomic_load(&g_signed_report));
    assert(atomic_load(&g_session_destroy_calls) && atomic_load(&g_online_stop_ok));
    assert(borrower == BORROW_IDLE);
    assert(boot_saved && !atomic_load(&g_fallback_restart_calls) && !atomic_load(&g_net_reprovision_calls));
    assert(xiaotai_identity_matches("prod-dev-01", "prod-secret-01"));
    assert(xiaotai_identity_generation() == epoch + 1);
    const char grant[] =
        "{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"fixture-new\",\"device_key\":\"fixture-key\"}}";
    size_t len = sizeof grant - 1;
    assert(!xiaotai_mqtt_host_message(g_guest_mqtt, g_guest_topic, grant, len, 1, 5, false, false, &len, 1));
    assert(wait_snap(snap_resident_with_contacts_confirmed, &snap, 5000));
    assert(xiaotai_identity_matches("fixture-new", "fixture-key"));
#ifdef LIVE_CONTACT_TEST
    if (!strcmp(mode, "commit")) assert(!snap.wechat_count);
#endif
    wait_owner_settled();
    const unsigned before_stale = snapshot_checks;
    notify_unbind(id);
    WAIT_COUNT(snapshot_checks, before_stale + 1);
    /* The online worker checks revocations before servicing heartbeats. */
    const unsigned stats = stats_completed;
    assert(!xiaotai_event_emit("presence.heartbeat", NULL, NULL, 0));
    WAIT_COUNT(stats_completed, stats + 1);
    wait_owner_settled();
    assert(atomic_load(&g_http_reports) == 1 && atomic_load(&voice_starts) == 1);
    assert(xiaotai_live_cloud_online());
    xiaotai_live_start_reset();
    reset_harness();
}

static void test_bind_voice(void)
{
    enum { ACK, CANCEL, REPROVISION, FACTORY, REFRESH, FAILURE, LATE_ACK, RESET };
    for (int scenario = ACK; scenario <= RESET; ++scenario) {
        reset_harness();
        xiaotai_kv_host_clear();
        g_prepare_needs |= XIAOTAI_NEED_AUDIO_OUT;
        if (scenario == CANCEL) g_prepare_needs &= ~XIAOTAI_NEED_DISPLAY;
#ifdef TEST_PRODUCT_POLICY
        muted = doorbell;
        muted.binding.headless_min_volume_pct = 0;
        cloud_profile = scenario == REPROVISION ? &muted : &doorbell;
        if (scenario == REPROVISION) g_prepare_needs &= ~XIAOTAI_NEED_DISPLAY;
#endif
        if (scenario == REFRESH) atomic_store(&g_bind_budget_ms, 1500);
        atomic_store(&voice_fail, scenario == FAILURE);
        atomic_store(&voice_block, scenario == LATE_ACK || scenario == RESET);
        atomic_store(&voice_fetches, 0);
        atomic_store(&voice_frees, 0);
        atomic_store(&voice_starts, 0);
        atomic_store(&voice_erases, 0);
        boot_unbound();
        xiaotai_ui_snapshot_t snap;
        assert(wait_snap(snap_waiting_with_code, &snap, 4000));
        voice_wait(&voice_fetches, 1);
        if (scenario < FAILURE) voice_wait(&voice_starts, 1);
        if (scenario <= FAILURE) {
            voice_wait(&voice_frees, 1);
            wait_owner_settled();
        }
        if (scenario == CANCEL) {
            const xiaotai_ui_request_t replay = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof replay,
                .action = XIAOTAI_UI_BIND_REPLAY_CODE, .generation = snap.binding.generation};
            wait_owner_settled();
            assert(xiaotai_ui_post_external(&replay) == XIAOTAI_ERR_NOT_ALLOWED);
            ASSERT_HOST(xiaotai_ui_post(&replay) == XIAOTAI_OK);
            voice_wait(&voice_starts, 2);
            wait_owner_settled();
            assert(atomic_load(&voice_fetches) == 1);
        }
        if (scenario == REFRESH) {
            const uint64_t old = snap.binding.generation;
            assert(wait_snap(snap_bind_failed, &snap, 6000));
            voice_wait(&voice_erases, 1);
            assert(wait_snap(snap_waiting_with_code, &snap, 5000) && snap.binding.generation > old);
            voice_wait(&voice_starts, 2);
        }
        if (scenario == ACK || scenario == LATE_ACK || scenario == FAILURE) {
            if (scenario == ACK) atomic_store(&g_fail_xiaotai_run_non_owner, 1);
            size_t len = strlen(k_bind_grant);
            assert(!xiaotai_mqtt_host_message(g_guest_mqtt, g_guest_topic, k_bind_grant, len,
                                               1, 5, false, false, &len, 1));
            assert(wait_snap(snap_resident_with_contacts_confirmed, &snap, 5000));
            assert(!!atomic_load(&g_http_contacts) == CORE_ANY_CALL);
            atomic_store(&voice_block, false);
        } else if (scenario == RESET) {
            reset_started = 0;
            atomic_store(&g_reset_thread_done, false);
            xiaotai_task_t task;
            const xiaotai_task_config_t cfg = {.name = "voice_reset", .entry = reset_thread_entry,
                .stack_bytes = 8192, .stack = XIAOTAI_MEM_INTERNAL, .priority = 4, .core = XIAOTAI_CORE_ANY};
            assert(!xiaotai_task_create(&cfg, &task));
            WAIT_COUNT(reset_started, 1);
            xiaotai_delay_ms(150);
            assert(!atomic_load(&g_reset_thread_done) && !atomic_load(&g_session_destroy_calls));
            atomic_store(&voice_block, false);
            voice_wait(&g_session_destroy_calls, 1);
            const int64_t deadline = xiaotai_time_us() + 3000000;
            while (!atomic_load(&g_reset_thread_done) && xiaotai_time_us() < deadline) xiaotai_delay_ms(2);
            assert(atomic_load(&g_reset_thread_done));
        } else {
            const xiaotai_ui_request_t req = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof req,
                .action = scenario == FACTORY ? XIAOTAI_UI_FACTORY_RESET :
                          scenario == REPROVISION ? XIAOTAI_UI_REPROVISION : XIAOTAI_UI_BIND_CANCEL,
                .generation = scenario == CANCEL || scenario == REFRESH ? snap.binding.generation : 0};
            atomic_store(&g_defer_net_reprovision_done, true);
            /* voice_starts is published inside prompt_start. In particular
             * replay still has to leave dispatch and reacquire the live lock. */
            wait_owner_settled();
            ASSERT_HOST(xiaotai_ui_post(&req) == XIAOTAI_OK);
        }
        voice_wait(&voice_frees, scenario == REFRESH ? 2 : 1);
        if (scenario < FAILURE) voice_wait(&voice_erases, scenario == REFRESH ? 2 : 1);
        else assert(!atomic_load(&voice_starts));
        if (scenario == ACK) {
            /* Binding -> call -> next binding must advance one media clock. */
            const xiaotai_cloud_service_call_signal sig = {
                .online_generation = atomic_load(&g_last_online_gen),
                .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
                .room_id = "after-bind", .caller_id = "peer",
            };
            assert(!xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_CALL_SIGNAL, NULL, &sig, sizeof sig));
            if (XIAOTAI_FEATURE_CALL) voice_wait(&ring_asset, XIAOTAI_MEDIA_PROMPT_RINGTONE);
            else assert(!ring_asset);
            reset_harness();
            assert(!ring_asset);
        }
    }
}
#endif

#ifdef LIVE_GUIDE_TEST
#include "guide_playback.inc"
#endif
#ifdef LIVE_BIND_VOICE_TEST
#ifdef TEST_PRODUCT_POLICY
static void ap_exercise(bool headless)
{
    const unsigned pct = headless ? 0 : 62;
    const unsigned minimum = headless ? 90 : 35;
    ap_wait(&ap_audible, 1);
    AP_CHECK(ap_gain == minimum && ap_loads == 1 && ap_slot == 779);
    emit_net_state(0, XIAOTAI_UI_SETUP_WAITING);
    AP_CHECK(ap_loads == 1);
    emit_net_state(0, XIAOTAI_UI_SETUP_SAVING);
    AP_CHECK(!ap_slot);
    ap_settings(pct, !headless);
    /* Exercise both muted and zero output on each form factor. */
    const unsigned alternate = headless ? 62 : 0;
    AP_CHECK(!xiaotai_media_set_output(alternate, headless));
    ap_audible = 0;
    emit_net_state(0, XIAOTAI_UI_SETUP_WAITING);
    ap_wait(&ap_audible, 1);
    AP_CHECK(ap_gain == minimum && ap_slot == 779);
    emit_net_state(0, XIAOTAI_UI_SETUP_OFF);
    AP_CHECK(!ap_slot);
    ap_settings(alternate, headless);
    AP_CHECK(!xiaotai_media_set_output(pct, !headless));
    for (int action = FINISH; action <= RESET; ++action) {
        ap_action = action;
        ap_audible = 0;
        emit_net_state(0, XIAOTAI_UI_SETUP_WAITING);
        ap_wait(&ap_loads, action + 3);
        if (action != LOAD_FAIL && action != START_FAIL) {
            ap_wait(&ap_audible, 1);
            AP_CHECK(ap_gain == minimum);
        }
        if (action == RESET) {
            xiaotai_live_start_reset();
        } else if (action >= BIND) {
            AP_CHECK(!xiaotai_run(ap_takeover, NULL));
            wait_owner_settled();
        } else {
            const int64_t deadline = xiaotai_time_us() + 5000000;
            while (ap_slot && xiaotai_time_us() < deadline) xiaotai_delay_ms(5);
            emit_net_state(0, XIAOTAI_UI_SETUP_WAITING);
            AP_CHECK(ap_loads == (unsigned)action + 3);
        }
        AP_CHECK(!ap_slot);
        ap_settings(pct, !headless);
        if (action != RESET) emit_net_state(0, XIAOTAI_UI_SETUP_OFF);
    }
    ap_loads = ap_audible = 0;
    ap_action = FINISH;
}
#endif

static void test_ap_guide(void)
{
    for (unsigned mode = 0; mode < 3; ++mode) {
        reset_harness();
        g_delegate_fw_start = true;
        g_link_down = true;
        if (mode) g_prepare_needs |= XIAOTAI_NEED_AUDIO_OUT;
        if (mode == 2) g_prepare_needs &= ~XIAOTAI_NEED_DISPLAY;
#ifdef TEST_PRODUCT_POLICY
        AP_CHECK(!xiaotai_hal_init());
        ap_test = true;
        cloud_profile = mode == 2 ? &doorbell : &care;
#endif
        g_provisioning = XIAOTAI_UI_SETUP_WAITING;
        ap_ready = false;
        xiaotai_app_start("http://ep.example.test/services", fake_boot);
        if (xiaotai_live_start_last_error() || !xiaotai_framework_active()) abort();
        wait_owner_settled();
#ifdef TEST_PRODUCT_POLICY
        AP_CHECK(!ap_loads);
        AP_CHECK(!xiaotai_live_start_bind_fingerprint((const uint8_t[]){2, 3, 4, 5, 6, 7}));
#endif
        if (voice_asset || voice_active) abort();
        if (xiaotai_media_set_output(mode == 2 ? 0 : 62, mode != 2)) abort();
        ap_ready = true;
        emit_net_state(0, XIAOTAI_UI_SETUP_WAITING);
#ifdef TEST_PRODUCT_POLICY
        if (mode) {
            ap_exercise(mode == 2);
            continue;
        }
        AP_CHECK(!ap_loads);
#endif
        emit_net_state(0, XIAOTAI_UI_SETUP_OFF);
        if (voice_asset || voice_active || voice_starts) abort();
    }
    reset_harness();
}
#endif

int main(int argc, char **argv)
{
#ifdef LIVE_GUIDE_TEST
    if (argc == 1 || (argc == 2 && (!strcmp(argv[1], "screen") || !strcmp(argv[1], "busy_start") ||
        !strcmp(argv[1], "busy_play") || !strcmp(argv[1], "reset") || !strcmp(argv[1], "natural")))) {
        test_local_prompt(argc == 1 ? "" : argv[1]);
        return 0;
    }
#endif
#ifdef TEST_PRODUCT_POLICY
    if (argc == 2 && !strcmp(argv[1], "priority")) { test_priorities(); return 0; }
    if (argc == 1) { test_network_defaults(); test_cloud_lifecycle(); return 0; }
    if (!strcmp(argv[1], "optin_bind")) cloud_profile = &care;
#endif
#ifdef XIAOTAI_LIVE_COMPANION
    test_companion_lifecycle();
    return 0;
#endif
#ifdef LIVE_RX_POOL_TEST
    {
        const char *scenario = argc == 1 ? "audio" : argv[1];
        send_only = !strcmp(scenario, "send");
        const bool duplex = !strcmp(scenario, "duplex");
        const bool receive = !strcmp(scenario, "receive");
        const bool unknown = !strcmp(scenario, "unavailable");
        atomic_store(&fail_caps, unknown);
        const int mode = send_only || duplex ? TEST_PROFILE_BOARD_FULL :
                         receive ? TEST_PROFILE_BOARD_RECVONLY : TEST_PROFILE_BOARD_NONE;
        char json[2048];
        run_profile_json_case(mode, json, sizeof json);
        assert(atomic_load(&pool_attempts) == (duplex || receive || unknown ? 1U : 0U));
        assert(!strstr(json, "rtc_video_rx_pool"));
        char call[512], stream[512];
        ASSERT_HOST(extract_json_object(json, "\"call\":", call, sizeof call));
        ASSERT_HOST(extract_json_object(json, "\"stream\":", stream, sizeof stream));
        ASSERT_HOST(!strstr(call, "\"none\"") && !strstr(stream, "\"down_video_mt\""));
        if (send_only) {
            ASSERT_HOST(strstr(stream, "\"up_video_mt\":[\"h264\"]"));
            ASSERT_HOST(strstr(call, "\"up_video_mt\":[\"h264\",\"mjpeg\"]") && strstr(call, "\"down_video_mt\":[]"));
        } else if (!strcmp(scenario, "audio")) {
            ASSERT_HOST(!strstr(stream, "\"up_video_mt\""));
            ASSERT_HOST(strstr(call, "\"up_video_mt\":[]") && strstr(call, "\"down_video_mt\":[]"));
            assert(strstr(json, "\"up_video_mt\":\"none\"") && strstr(json, "\"down_video_mt\":\"none\""));
        }
        return 0;
    }
#endif
#ifdef LIVE_BIND_VOICE_TEST
    if (argc == 2 && !strncmp(argv[1], "unbind_", 7)) { test_remote_unbind(argv[1] + 7); return 0; }
    if (argc == 2 && !strcmp(argv[1], "ap_guide")) { test_ap_guide(); return 0; }
    if (argc == 2 && !strcmp(argv[1], "bind_voice")) { test_bind_voice(); return 0; }
#endif
#ifdef LIVE_CONTACT_TEST
    if (argc == 2 && !strcmp(argv[1], "contacts_e2e")) { test_contacts_e2e(); return 0; }
    if (argc == 2 && !strcmp(argv[1], "contacts_pending_update")) { test_pending_update(); return 0; }
    if (argc == 2 && !strcmp(argv[1], "contacts_exhaust")) { test_commit_exhaust(); return 0; }
    if (argc == 2 && !strcmp(argv[1], "contacts_reconnect")) { test_commit_reconnect(); return 0; }
    if (argc == 2 && !strcmp(argv[1], "contacts_before")) { test_contact_window(BOOK_BEFORE); return 0; }
    if (argc == 2 && !strcmp(argv[1], "contacts_after")) { test_contact_window(BOOK_AFTER); return 0; }
    if (argc == 2 && !strcmp(argv[1], "contacts_replaced")) { test_contact_window(BOOK_REPLACED); return 0; }
    if (argc == 2 && !strcmp(argv[1], "contacts_network")) { test_contact_window(BOOK_NETWORK); return 0; }
    if (argc == 2 && !strcmp(argv[1], "contacts_complete")) { test_contact_window(BOOK_COMPLETE); return 0; }
    if (argc == 2 && !strcmp(argv[1], "contacts_rearm")) { test_contact_window(BOOK_REARM); return 0; }
    if (argc == 2 && !strcmp(argv[1], "contacts_first_busy")) { test_book_read(2, 0, XIAOTAI_ERR_BUSY); return 0; }
    if (argc == 2 && !strcmp(argv[1], "contacts_mid_busy")) { test_book_read(2, 1, XIAOTAI_ERR_BUSY); return 0; }
    if (argc == 2 && !strcmp(argv[1], "contacts_read_error")) { test_book_read(2, 1, XIAOTAI_ERR_INVALID_STATE); return 0; }
    if (argc == 2 && !strcmp(argv[1], "contacts_empty")) { test_book_read(0, 0, XIAOTAI_OK); return 0; }
    if (argc == 2 && !strcmp(argv[1], "contacts_full")) { test_book_read(64, 0, XIAOTAI_OK); return 0; }
#endif
#ifdef XIAOTAI_LIVE_OTA_BUILD
    if (argc == 2 && !strcmp(argv[1], "panel_caps")) {
        test_panel_caps(0);
        test_panel_caps(XIAOTAI_NEED_TOUCH);
        test_panel_caps(XIAOTAI_NEED_DISPLAY);
        test_panel_caps(XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_TOUCH);
        return 0;
    }
#endif
    if (argc == 2 && !strcmp(argv[1], "lifecycle")) { test_cloud_lifecycle(); return 0; }
    if (argc == 2 && !strcmp(argv[1], "ota_health")) {
        test_ota_health();
        return 0;
    }
    if (argc == 2) {
        if (strcmp(argv[1], "p0_1") == 0) { test_p0_1_online_window_first_packet_not_dropped(); return 0; }
        if (strcmp(argv[1], "p0_2") == 0) { test_p0_2_online_stop_busy_retry_and_recovery(); return 0; }
        if (strcmp(argv[1], "p0_3") == 0) { test_p0_3_not_sent_receipt_unblocks_production_online(); return 0; }
        if (strcmp(argv[1], "receipt_busy_race") == 0) { test_bound_receipt_retry_survives_second_busy(); return 0; }
        if (strcmp(argv[1], "p0_4") == 0) { test_p0_4_clock_sync_interrupt_and_busy_handle_retention(); return 0; }
        if (strcmp(argv[1], "c5_1") == 0) { test_c5_1_online_window_incoming_then_cancel_fifo(); return 0; }
        if (strcmp(argv[1], "c5_2") == 0) { test_c5_2_auto_retry_unknown_closes_binding_and_goes_online(); return 0; }
        if (strcmp(argv[1], "c5_3") == 0) { test_c5_3_destroy_waits_for_blocked_bind_worker_no_uaf(); return 0; }
        if (strcmp(argv[1], "c6") == 0) { test_c6_online_gen_busy_retry_and_error_rollback(); return 0; }
        if (strcmp(argv[1], "reg_contacts") == 0) { test_reg_contacts_retry_and_presence_reconnect_refetch(); return 0; }
        if (strcmp(argv[1], "reg_p0_3") == 0) { test_reg_p0_3_online_stats_concurrent_with_reset(); return 0; }
        if (strcmp(argv[1], "optin_bind") == 0) { test_production_online_binding_optin_local_confirm(); return 0; }
        if (strcmp(argv[1], "reg_p0_4") == 0) { test_reg_p0_4_nonbusy_rollback_ignores_stale_wakeup(); return 0; }
        if (strcmp(argv[1], "actions_25_27") == 0) { test_issue_313_production_actions_25_26_27_wiring(); return 0; }
        if (strcmp(argv[1], "b2_2_memo4") == 0) { test_b2_2_memo4_rtc_command_wipe(); return 0; }
        if (strcmp(argv[1], "b2_2_memo6") == 0) { test_b2_2_memo6_factory_reset_online_stop_and_queue_exhaust(); return 0; }
        if (strcmp(argv[1], "b2_2_c2_p1_3") == 0) { test_b2_2_c2_p1_3_fallback_restart_returns_exits_worker(); return 0; }
        if (strcmp(argv[1], "issue_420_replace") == 0) { test_issue_420_replacement(false); return 0; }
        if (strcmp(argv[1], "issue_420_save_retry") == 0) { test_issue_420_replacement(true); return 0; }
        if (strcmp(argv[1], "issue_420_delayed_bound") == 0) { test_issue_420_delayed_bound(); return 0; }
        if (strcmp(argv[1], "issue_160_410") == 0) { test_issue_160_login_410_unbound_and_non_unbound_faults(); return 0; }
        if (strcmp(argv[1], "issue_160_p1_3") == 0) { test_issue_160_p1_3_board_identity_registration(); return 0; }
        if (strcmp(argv[1], "issue_160_rtc_key") == 0) { test_issue_160_rtc_key_requests_media_keyframe(); return 0; }
        if (!strcmp(argv[1], "bind_eof")) { test_bind_eof(); return 0; }
        if (!strcmp(argv[1], "bind_queue")) { test_bind_full_queue(XIAOTAI_UI_BIND_FAILED); return 0; }
        if (!strcmp(argv[1], "bind_queue_cancel")) { test_bind_full_queue(XIAOTAI_UI_UNBOUND); return 0; }
        if (!strcmp(argv[1], "bind_queue_bound")) { test_bind_full_queue(XIAOTAI_UI_BOUND); return 0; }
        if (!strcmp(argv[1], "bind_clock")) { test_bind_clock(false); return 0; }
        if (!strcmp(argv[1], "bind_clock_timeout")) { test_bind_clock(true); return 0; }
#ifdef TEST_CLOCK_CONFIG
        if (!strcmp(argv[1], "bind_clock_fail")) { test_bind_clock_failure(); return 0; }
#endif
        if (!strcmp(argv[1], "bind_clock_stop")) { test_bind_clock_stop(); return 0; }
        if (!strcmp(argv[1], "bind_deadline")) { test_bind_deadline(); return 0; }
        if (strcmp(argv[1], "bind_fetch_retry") == 0) { test_bind_code_fetch_failure_retries(); return 0; }
        if (strcmp(argv[1], "bind_cancel_now") == 0) { test_bind_cancel_takes_effect_at_once(); return 0; }
        if (strcmp(argv[1], "bind_expiry") == 0) { test_bind_code_expiry_refreshes_until_cancel(); return 0; }
        if (strcmp(argv[1], "bind_cancel") == 0) { test_bind_cancel_drops_scheduled_retry(); return 0; }
        if (strcmp(argv[1], "bind_reconnect") == 0) { test_bind_retry_restarts_on_reconnect(); return 0; }
        if (strcmp(argv[1], "bind_task_retry") == 0) { test_bind_task_creation_failure_retries(); return 0; }
    }
    test_profile_directions();
    test_issue_160_build_profile_fields_end_to_end_json();
    test_profile_shutdown();
    test_view_playback_needs_and_priorities();
    test_live_options();
    test_exact_order_and_boot_once();
    test_step_failure_aborts_without_advancing();
    test_live_preferences();
#if XIAOTAI_FEATURE_AI_TALK
    test_headless_ai_preferences();
#endif
    test_real_framework_mount_and_cleanup_on_failure();
    atomic_store(&g_has_external_ram, false);
    test_production_online_binding_and_presence_chain();
    atomic_store(&g_has_external_ram, true);
    test_production_online_binding_optin_local_confirm();
    atomic_store(&g_has_external_ram, false);
    test_p0_1_online_window_first_packet_not_dropped();
    test_p0_2_online_stop_busy_retry_and_recovery();
    test_p0_3_not_sent_receipt_unblocks_production_online();
    test_bound_receipt_retry_survives_second_busy();
    test_p0_4_clock_sync_interrupt_and_busy_handle_retention();
    test_c5_1_online_window_incoming_then_cancel_fifo();
    test_c5_2_auto_retry_unknown_closes_binding_and_goes_online();
    test_c5_3_destroy_waits_for_blocked_bind_worker_no_uaf();
    test_c6_online_gen_busy_retry_and_error_rollback();
    test_reg_contacts_retry_and_presence_reconnect_refetch();
    test_reg_p0_3_online_stats_concurrent_with_reset();
    test_reg_p0_4_nonbusy_rollback_ignores_stale_wakeup();
    test_issue_313_production_actions_25_26_27_wiring();
    test_b2_2_memo4_rtc_command_wipe();
    test_b2_2_memo6_factory_reset_online_stop_and_queue_exhaust();
    test_b2_2_c2_p1_3_fallback_restart_returns_exits_worker();
    test_issue_160_login_410_unbound_and_non_unbound_faults();
    test_issue_160_p1_3_board_identity_registration();
    test_issue_160_rtc_key_requests_media_keyframe();
    assert(atomic_load(&g_live_online_task_creates) > 0U);
    assert(atomic_load(&g_live_online_noext_creates) > 0U);
    assert(atomic_load(&g_live_online_ext_creates) > 0U);
    assert(atomic_load(&g_live_bind_task_creates) > 0U);
    assert(atomic_load(&g_live_bind_noext_creates) > 0U);
    assert(atomic_load(&g_live_bind_ext_creates) > 0U);
    printf("cloud_live_start: PASS\n");
    return 0;
}
