// SPDX-License-Identifier: MIT
/* L2 live assembly. The framework owner publishes cached views and routes
 * events. The online worker serializes binding, login, profile and contacts.
 * Stop and join it before destroying the session. Keep startup separate from
 * the bare-metal core/cloud/src probe and the desk business library. */
#include "live_start.h"
#if defined(XIAOTAI_LIVE_SURFACE_IO) && XIAOTAI_LIVE_SURFACE_IO
#include "live_process.h"
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "first_identity.h"
#include "live_binding.h"
#include "live_binding_prompt.h"
#include "live_internal.h"
#ifdef XIAOTAI_LIVE_OTA_BUILD
#include "live_ota.h"
#endif
#include "xiaotai/app_start.h"
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
#include "live_station.h"
#include "live_choices.h"
#include "local.h"
#endif
#include "xiaotai/at.h"
#include "xiaotai/cloud_service.h"
#include "xiaotai/framework.h"
#include "xiaotai/identity.h"
#include "xiaotai/preferences.h"
#include "xiaotai/live_assembly.h"
#include "xiaotai/live_business.h"
#include "xiaotai/media_control.h"
#include "xiaotai/net_link.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/sys.h"
#include "xiaotai/ui_contract.h"

#define TAG "live_start"
#ifndef XIAOTAI_BOARD_ID
#define XIAOTAI_BOARD_ID "xiaotai"
#endif
/* Set only for boards whose manifest writes "profile_model": the model name
 * already deployed firmware reported for this hardware. */
#ifndef XIAOTAI_PROFILE_MODEL
#define XIAOTAI_PROFILE_MODEL XIAOTAI_BOARD_ID
#endif
#define LIVE_START_RING_TIMEOUT_MS 30000U
#define LIVE_START_ANSWER_TIMEOUT_MS 15000U
#define LIVE_START_HTTP_TIMEOUT_MS 15000U
#define LIVE_START_ONLINE_TIMEOUT_MS 15000U
#define LIVE_START_CLOCK_TIMEOUT_MS 15000U
#define LIVE_START_CLOCK_STEP_MS 50U
#define LIVE_START_BIND_BUDGET_MS 180000U
#define LIVE_START_CLEANUP_MARGIN_MS 10000U
#define LIVE_START_BUSY_RETRY_MS 50U
#define LIVE_START_RETRY_MS 2000U
#define LIVE_START_BIND_RETRY_MAX_MS 60000U
#define LIVE_START_CONTACTS_RETRY_BASE_MS 2000U
#define LIVE_START_CONTACTS_RETRY_MAX_MS 60000U
#define LIVE_START_WORKER_STACK_BYTES 8192U
#define LIVE_START_WORKER_STACK_BYTES_EXTERNAL 16384U
#define LIVE_START_WORKER_PRIORITY 4U
#define LIVE_START_CONTACTS_CAP 64U
#define LIVE_START_URL_MAX 256U
#define LIVE_START_PENDING_SIG_CAP 8U
#define LIVE_START_FACTORY_RESET_NET_TIMEOUT_MS 5000U
#define LIVE_START_FACTORY_RESET_OWNER_RETRY_MS 20U
#define LIVE_START_FACTORY_RESET_OWNER_RETRY_MAX 50U
#define LIVE_START_FACTORY_RESET_STOP_RETRY_MAX 10U

static xiaotai_err_t s_last_err = XIAOTAI_OK;
/* Startup may finish after the first profile reply. Neither alone is enough. */
enum {
    BOOT_STARTED = 1U,
    BOOT_FAILED = 2U,
    BOOT_UNBOUND = 4U,
    BOOT_BOUND = 8U,
    BOOT_PROFILE_ACCEPTED = 16U,
};
static atomic_uint s_boot_health;

xiaotai_app_ota_health_t xiaotai_app_ota_health(void)
{
    const unsigned flags = atomic_load(&s_boot_health);
    if (flags & BOOT_FAILED) return XIAOTAI_APP_OTA_START_FAILED;
    if (!(flags & BOOT_STARTED)) return XIAOTAI_APP_OTA_PENDING;
    if (!(flags & (BOOT_UNBOUND | BOOT_BOUND))) return XIAOTAI_APP_OTA_PENDING;

    /* A missing primary record is not a final answer. The network worker
     * can still select an automatic fallback after the module init phase. */
    switch (xiaotai_net_live_boot_network()) {
    case XIAOTAI_LIVE_BOOT_NET_SAVED:
    case XIAOTAI_LIVE_BOOT_NET_LAUNCHER:
    case XIAOTAI_LIVE_BOOT_NET_IMPORTED:
        if (flags & BOOT_BOUND)
            return (flags & BOOT_PROFILE_ACCEPTED) ? XIAOTAI_APP_OTA_READY : XIAOTAI_APP_OTA_PENDING;
        break;
    case XIAOTAI_LIVE_BOOT_NET_NONE:
        break;
    default:
        return XIAOTAI_APP_OTA_PENDING;
    }
    return xiaotai_time_us() >= 10000000LL ? XIAOTAI_APP_OTA_READY : XIAOTAI_APP_OTA_PENDING;
}

static char s_url[LIVE_START_URL_MAX];
static xiaotai_cloud_service_session *s_cloud_session;

/* Static lifetime descriptors and tables required by xiaotai_framework_start(). */
static xiaotai_module_t s_identity_mod;
static xiaotai_module_t s_net_mod;
static xiaotai_module_t s_live_mod;
enum { LIVE_BUILTIN_COUNT = 3 };
_Static_assert(XIAOTAI_FRAMEWORK_MAX_MODULES >= LIVE_BUILTIN_COUNT, "live modules exceed capacity");
static const xiaotai_module_t *s_modules[XIAOTAI_FRAMEWORK_MAX_MODULES];
static xiaotai_live_options_t s_options;
static bool s_start_called;
static bool s_video_bound;
static xiaotai_application_t s_ui_app;
static xiaotai_application_t s_console_app;
static const xiaotai_application_t *s_applications[2];

/* Serialized online/binding coordinator state (guarded by s_coord_lock). */
static xiaotai_mutex_t s_coord_lock;
static xiaotai_mutex_t s_session_lock;
static xiaotai_signal_t s_worker_sig;
static xiaotai_signal_t s_worker_done;
static atomic_bool s_sync_ready;
static bool s_worker_running;
static bool s_worker_stop;
static bool s_net_up;
static uint32_t s_net_gen;
static int64_t s_net_refresh_due_us;
static uint32_t s_net_refresh_gen, s_net_refresh_job, s_net_refresh_serial;
static bool s_mac_valid;
static uint8_t s_mac[XIAOTAI_IDENTITY_MAC_BYTES];
static bool s_online_active;
static bool s_online_starting;
static bool s_pending_drain_ready;
static bool s_online_stop_pending;
static uint32_t s_online_net_gen;
static uint64_t s_online_gen;
static uint32_t s_online_identity_gen;
static uint64_t s_pending_drain_gen;
static int64_t s_online_next_retry_us;
static uint32_t s_online_retry_net_gen;
static bool s_profile_dirty;
/* Protected by coord_lock. A sync acknowledges only requests seen before the fetch. */
static uint32_t s_contacts_requested;
static uint32_t s_contacts_completed;
static uint32_t s_contacts_retry_count;
static int64_t s_contacts_next_retry_us;
static uint32_t s_contacts_retry_base_ms;
static bool s_stats_log_dirty;
static xiaotai_cloud_service_online_stats s_last_cloud; /* owner only, retained across busy reads */
static bool s_bind_started;
static bool s_bind_auto_retried;
static uint32_t s_bind_retry_ms;      /* wait before the last scheduled code request */
static int64_t s_bind_next_retry_us;  /* no new code before this time */
static int64_t s_bind_code_us;        /* when the current code appeared; 0 without one */
static uint64_t s_bind_failed_gen;    /* attempt whose failure is already scheduled */
static bool s_bind_cancelled;         /* by the user: no new code until the network returns */
static bool s_bind_require_local_confirm = (XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM != 0);
static uint32_t s_available_needs;
static bool s_has_available_needs;
typedef enum {
    FR_PHASE_IDLE = 0,
    FR_PHASE_WAIT_NET,
    FR_PHASE_WAIT_IDENTITY,
    FR_PHASE_WAIT_OWNER_FINISH,
    FR_PHASE_DONE
} factory_reset_phase_t;

static uint64_t s_bind_gen;
static uint64_t s_pending_bind_gen;
static uint64_t s_pending_retry_gen;
static bool s_factory_reset_pending;
static bool s_factory_reset_hold;
static bool s_factory_reset_finish_pending;
static factory_reset_phase_t s_factory_reset_phase;
static uint32_t s_factory_reset_gen;
static uint32_t s_factory_reset_timer;
static uint32_t s_factory_reset_timeout_ms;
static uint32_t s_factory_reset_finish_retries;
static uint32_t s_factory_reset_stop_retries;
static xiaotai_err_t s_factory_reset_erase_err;
static uint32_t s_rebind_gen;
static uint64_t s_rebind_after_bind_gen;
static enum { REBIND_IDLE, REBIND_NEEDED, REBIND_POSTED } s_rebind_transition;

static void owner_finish_factory_reset(void *ctx);
typedef struct {
    enum { DEVICE_SIGNAL, VOIP_SIGNAL, ROOM_SIGNAL } kind;
    union {
        xiaotai_cloud_service_call_signal device;
        xiaotai_cloud_service_voip_signal voip;
        xiaotai_cloud_service_room_signal room;
    };
} pending_signal_t;

static void deliver_signal(const pending_signal_t *sig)
{
    switch (sig->kind) {
    case VOIP_SIGNAL: live_voip_signal(&sig->voip); break;
    case ROOM_SIGNAL: live_room_signal(&sig->room); break;
    case DEVICE_SIGNAL: (void)xiaotai_live_feed_call_signal(&sig->device); break;
    }
}

static pending_signal_t s_pending_signals[LIVE_START_PENDING_SIG_CAP];
static size_t s_pending_sig_head;
static size_t s_pending_sig_count;

static void ensure_sync(void)
{
    if (!atomic_load(&s_sync_ready)) {
        if (xiaotai_mutex_init(&s_coord_lock) == XIAOTAI_OK &&
            xiaotai_mutex_init(&s_session_lock) == XIAOTAI_OK &&
            xiaotai_signal_init(&s_worker_sig) == XIAOTAI_OK &&
            xiaotai_signal_init(&s_worker_done) == XIAOTAI_OK) {
            atomic_store(&s_sync_ready, true);
        }
    }
}

static void coord_lock(void)
{
    ensure_sync();
    (void)xiaotai_mutex_lock(&s_coord_lock, XIAOTAI_WAIT_FOREVER);
}

static void coord_unlock(void) { xiaotai_mutex_unlock(&s_coord_lock); }

/* Dedicated leaf lock guarding s_cloud_session lifetime against concurrent
 * xiaotai_live_start_online_stats() reads and teardown. Never nested with
 * s_coord_lock. Owner diagnostics may only try the lock without waiting. */
static void session_lock(void)
{
    ensure_sync();
    (void)xiaotai_mutex_lock(&s_session_lock, XIAOTAI_WAIT_FOREVER);
}

static void session_unlock(void) { xiaotai_mutex_unlock(&s_session_lock); }

static void wake_worker(void)
{
    if (atomic_load(&s_sync_ready)) {
        xiaotai_signal_give(&s_worker_sig);
    }
}

/* A new link event supersedes any queued read, even if down/up reused a generation. */
static void net_refresh_locked(bool busy)
{
    s_net_refresh_job = 0U;
    s_net_refresh_gen = s_net_gen;
    s_net_refresh_due_us = busy ? xiaotai_time_us() + LIVE_START_BUSY_RETRY_MS * 1000LL : 0;
}

static void owner_refresh_net(void *ctx)
{
    const uint32_t job = (uint32_t)(uintptr_t)ctx;
    coord_lock();
    const bool current = !s_worker_stop && job == s_net_refresh_job && s_net_refresh_gen == s_net_gen;
    coord_unlock();
    if (!current) return;

    const xiaotai_err_t err = xiaotai_live_refresh_net_snapshot();
    coord_lock();
    if (job == s_net_refresh_job) net_refresh_locked(err != XIAOTAI_OK);
    coord_unlock();
    wake_worker();
}

/* Only the worker posts retries. Do not wait on the snapshot lock or the owner queue. */
static void retry_net_refresh(void)
{
    coord_lock();
    uint32_t job = 0U;
    if (!s_worker_stop && s_net_refresh_due_us && !s_net_refresh_job &&
        xiaotai_time_us() >= s_net_refresh_due_us) {
        if (!++s_net_refresh_serial) ++s_net_refresh_serial;
        job = s_net_refresh_job = s_net_refresh_serial;
    }
    coord_unlock();
    if (job && xiaotai_run(owner_refresh_net, (void *)(uintptr_t)job) != XIAOTAI_OK) {
        coord_lock();
        if (job == s_net_refresh_job) net_refresh_locked(true);
        coord_unlock();
    }
}

static void copy_bounded(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0U) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    const size_t n = strnlen(src, cap - 1U);
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static uint32_t sat_u32(size_t bytes)
{
    return bytes >= UINT32_MAX ? UINT32_MAX : (uint32_t)bytes;
}

/* Owner only. The live view supplies the current device ID, binding, role
 * and monotonic uptime at read time so they cannot outlive an identity. */
static void refresh_diagnostics(void)
{
    xiaotai_ui_diag_view_t diag = {
        .has_external_mem = xiaotai_mem_has_external(),
        .audio_ready = (s_available_needs & XIAOTAI_NEED_AUDIO_OUT) != 0,
        .camera_ready = (s_available_needs & XIAOTAI_NEED_CAMERA) != 0,
#ifdef XIAOTAI_LIVE_OTA_BUILD
        .build_number = XIAOTAI_LIVE_OTA_BUILD,
#endif
    };
    xiaotai_firmware_t fw = {0};
    xiaotai_firmware(&fw);
    copy_bounded(diag.firmware_version, sizeof diag.firmware_version, fw.version);
    xiaotai_mem_stats_t stats = {0};
    xiaotai_mem_stats(XIAOTAI_MEM_INTERNAL, &stats);
    diag.internal_free_bytes = sat_u32(stats.free);
    diag.internal_min_free_bytes = sat_u32(stats.minimum_free);
    if (diag.has_external_mem) {
        xiaotai_mem_stats(XIAOTAI_MEM_BULK, &stats);
        diag.bulk_free_bytes = sat_u32(stats.free);
    }
    if (atomic_load(&s_sync_ready) && xiaotai_mutex_lock(&s_session_lock, 0U)) {
        xiaotai_cloud_service_online_stats sample = {0};
        if (!s_cloud_session || xiaotai_cloud_service_online_snapshot(s_cloud_session, &sample) != XIAOTAI_ERR_BUSY)
            s_last_cloud = sample;
        session_unlock();
    }
    diag.online_count = s_last_cloud.online;
    diag.offline_count = s_last_cloud.offline;
    diag.heartbeat_count = s_last_cloud.heartbeats;
    diag.publish_failures = s_last_cloud.publish_failures;
    (void)xiaotai_live_set_diag_info(&diag);
}

static uint32_t s_link_timer;

static void refresh_link(void *ctx)
{
    const uintptr_t attempt = (uintptr_t)ctx;
    s_link_timer = 0;
    xiaotai_net_link_info_t link;
    const xiaotai_err_t err = xiaotai_net_link_snapshot(&link);
    if (err == XIAOTAI_ERR_BUSY && attempt < 3) {
        if (xiaotai_timer_start(50, refresh_link, (void *)(attempt + 1), &s_link_timer))
            XIAOTAI_LOGW(TAG, "link refresh timer unavailable");
    }
    if (err) return;
    xiaotai_ui_network_view_t view = {
        .connected = link.up, .has_ipv4 = link.has_ipv4, .channel = link.channel,
        .cloud_connected = xiaotai_live_cloud_online(), .time_synced = xiaotai_clock_synced(),
        .signal_bars = link.up ? 0 : XIAOTAI_UI_SIGNAL_DISCONNECTED,
    };
    memcpy(view.ssid, link.ssid, sizeof view.ssid);
    if (link.rssi_valid) {
        view.rssi_dbm = link.rssi_dbm;
        view.signal_bars = link.rssi_dbm >= -60 ? 3 : link.rssi_dbm >= -75 ? 2 : 1;
    }
    const uint8_t *ip = link.ipv4, *mac = link.mac;
    if (link.has_ipv4)
        snprintf(view.ipv4, sizeof view.ipv4, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
    if (link.mac_valid)
        snprintf(view.mac, sizeof view.mac, "%02X:%02X:%02X:%02X:%02X:%02X",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    (void)xiaotai_live_set_network_info(&view);
}

static void refresh_views(void *ctx)
{
    (void)ctx;
    xiaotai_timer_cancel(s_link_timer);
    refresh_link(NULL);
    refresh_diagnostics();
}

static void on_link_event(const xiaotai_event_t *event, void *ctx)
{
    (void)event;
    refresh_views(ctx);
}

static void set_cloud_online(bool online, uint64_t generation)
{
    (void)xiaotai_live_set_online(online, generation);
    if (xiaotai_on_owner()) refresh_views(NULL);
    else (void)xiaotai_run(refresh_views, NULL);
}

static bool version_text_valid(const char *v)
{
    return v != NULL && v[0] >= '0' && v[0] <= '9';
}

static xiaotai_media_video_capabilities_t s_video;

/* The media query describes board hardware, not which display started.
 * Keep camera uplink when the prepared assembly has no display sink. */
static xiaotai_media_status_t live_video_capabilities(xiaotai_media_video_capabilities_t *out)
{
    const xiaotai_media_status_t status = xiaotai_media_get_video_capabilities(out);
    if (status == XIAOTAI_MEDIA_OK && s_has_available_needs && !(s_available_needs & XIAOTAI_NEED_CAMERA)) {
        out->up_mask = out->duplex_mask = 0U;
    }
    if (status == XIAOTAI_MEDIA_OK && s_has_available_needs && !(s_available_needs & XIAOTAI_NEED_DISPLAY)) {
        out->screen_width = out->screen_height = 0U;
        out->down_mask = out->duplex_mask = 0U;
    }
    return status;
}

static void live_board_identity(xiaotai_at_board_identity_t *identity)
{
    if (!identity) return;
    xiaotai_firmware_t fw = {0};
    xiaotai_firmware(&fw);
    identity->model = XIAOTAI_BOARD_ID;
#ifdef XIAOTAI_BOARD_REVISION
    identity->revision = XIAOTAI_BOARD_REVISION;
#else
    identity->revision = NULL;
#endif
    identity->profile_model = XIAOTAI_PROFILE_MODEL;
    identity->profile_chip = (fw.chip && fw.chip[0]) ? fw.chip : "generic";
}

static const xiaotai_at_board_t s_live_at_board = {
    .identity = live_board_identity,
    .report = NULL,
};

static void build_profile_fields(xiaotai_cloud_service_profile_fields *out)
{
    memset(out, 0, sizeof(*out));
    coord_lock();
    const xiaotai_media_video_capabilities_t caps = s_video;
    coord_unlock();
    live_profile_scenes(out, caps);
    /* Boot reports available video directions. Only an explicit withdrawal
     * should send an empty array. VoIP always describes both directions. */
    if (out->stream.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE)
        out->stream.up_video = XIAOTAI_CLOUD_SERVICE_CODEC_UNKNOWN;
    if (out->stream.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE)
        out->stream.down_video = XIAOTAI_CLOUD_SERVICE_CODEC_UNKNOWN;
    if (out->call.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE)
        out->call.up_video = XIAOTAI_CLOUD_SERVICE_CODEC_UNKNOWN;
    if (out->call.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE)
        out->call.down_video = XIAOTAI_CLOUD_SERVICE_CODEC_UNKNOWN;
    xiaotai_firmware_t fw = {0};
    xiaotai_firmware(&fw);
    copy_bounded(out->version, sizeof(out->version), version_text_valid(fw.version) ? fw.version : "3.0.0-dev");
#ifdef XIAOTAI_LIVE_OTA_BUILD
    /* Use the same build as the OTA query, not the three-part version default. */
    if (version_text_valid(fw.version)) out->build_number = XIAOTAI_LIVE_OTA_BUILD;
#endif
    copy_bounded(out->chip, sizeof(out->chip), (fw.chip && fw.chip[0]) ? fw.chip : "generic");
    copy_bounded(out->board, sizeof(out->board), XIAOTAI_PROFILE_MODEL);
    copy_bounded(out->family, sizeof(out->family), "xiaotai");
}

static bool ensure_clock_synced(void)
{
    if (xiaotai_clock_synced()) {
        (void)xiaotai_live_set_wall_clock(true, xiaotai_clock_unix_ms());
        return true;
    }
    static const char *const k_time_servers[] = {"ntp.aliyun.com", "pool.ntp.org"};
    static const xiaotai_clock_config_t k_clock_cfg = {
        .servers = k_time_servers,
        .server_count = sizeof(k_time_servers) / sizeof(k_time_servers[0]),
        .timezone = "CST-8",
        .probe = false,
    };
    (void)xiaotai_clock_init(&k_clock_cfg);
    const int64_t deadline = xiaotai_time_us() + (int64_t)LIVE_START_CLOCK_TIMEOUT_MS * 1000LL;
    for (;;) {
        coord_lock();
        const bool abort_wait = s_worker_stop || !s_net_up;
        coord_unlock();
        if (abort_wait) return false;

        const xiaotai_err_t cerr = xiaotai_clock_sync(0U);
        if (cerr == XIAOTAI_OK || xiaotai_clock_synced()) {
            (void)xiaotai_live_set_wall_clock(true, xiaotai_clock_unix_ms());
            return true;
        }
        if (cerr != XIAOTAI_ERR_TIMEOUT) return false;

        const int64_t now = xiaotai_time_us();
        if (now >= deadline) return false;
        const int64_t rem_ms = (deadline - now + 999LL) / 1000LL;
        const uint32_t step =
            (rem_ms < (int64_t)LIVE_START_CLOCK_STEP_MS) ? (uint32_t)rem_ms : LIVE_START_CLOCK_STEP_MS;
        (void)xiaotai_signal_take(&s_worker_sig, step);
    }
}

static void bind_retry_clear_locked(void)
{
    s_bind_retry_ms = 0U;
    s_bind_next_retry_us = 0;
    s_bind_code_us = 0;
    s_bind_cancelled = false;
}

/* A code that could not be fetched or has expired is replaced without a user
 * action. Waits double up to the maximum unless the last code had its time. */
static void bind_retry_schedule(void)
{
    coord_lock();
    const int64_t now = xiaotai_time_us();
    if (s_bind_code_us != 0 && now - s_bind_code_us >= (int64_t)LIVE_START_BIND_RETRY_MAX_MS * 1000LL) {
        s_bind_retry_ms = 0U;
    }
    s_bind_code_us = 0;
    s_bind_retry_ms = s_bind_retry_ms == 0U ? LIVE_START_RETRY_MS : s_bind_retry_ms * 2U;
    if (s_bind_retry_ms > LIVE_START_BIND_RETRY_MAX_MS) s_bind_retry_ms = LIVE_START_BIND_RETRY_MAX_MS;
    s_bind_next_retry_us = now + (int64_t)s_bind_retry_ms * 1000LL;
    s_bind_started = false;
    coord_unlock();
    wake_worker();
}

static void owner_trigger_first_bind(void *ctx)
{
    (void)ctx;
    coord_lock();
    /* The worker may have asked just before the cancel reached the owner. */
    if (s_bind_cancelled) s_bind_started = false;
    const uint64_t gen = s_bind_cancelled ? 0U : s_pending_bind_gen;
    s_pending_bind_gen = 0U;
    coord_unlock();
    if (gen == 0U) return;
    const xiaotai_err_t err = xiaotai_live_first_bind_start(gen);
    if (err != XIAOTAI_OK && err != XIAOTAI_ERR_BUSY) {
        XIAOTAI_LOGW(TAG, "first bind start returned %d", (int)err);
        bind_retry_schedule();
    }
}

static void owner_retry_bind_receipt(void *ctx)
{
    (void)ctx;
    coord_lock();
    const uint64_t gen = s_pending_retry_gen;
    s_pending_retry_gen = 0U;
    coord_unlock();
    if (gen == 0U) return;
    const xiaotai_err_t err = xiaotai_live_binding_action(XIAOTAI_UI_BIND_RETRY, gen, false);
    if (err != XIAOTAI_OK && err != XIAOTAI_ERR_BUSY) {
        (void)xiaotai_live_binding_close_bound();
    }
}

static void log_mqtt_stats(xiaotai_cloud_service_session *session, const char *reason)
{
    if (!session) return;
    xiaotai_cloud_service_online_stats st = {0};
    const xiaotai_err_t serr = xiaotai_cloud_service_online_snapshot(session, &st);
    if (serr == XIAOTAI_OK) {
        XIAOTAI_LOGI(TAG,
                     "cloud mqtt stats (%s): connected=%u online=%lu offline=%lu heartbeats=%lu skipped=%lu publish_failures=%lu",
                     reason ? reason : "poll", st.connected ? 1U : 0U, (unsigned long)st.online,
                     (unsigned long)st.offline, (unsigned long)st.heartbeats,
                     (unsigned long)st.heartbeats_skipped, (unsigned long)st.publish_failures);
    } else if (serr != XIAOTAI_ERR_BUSY) {
        XIAOTAI_LOGW(TAG, "cloud mqtt stats (%s) unavailable: err=%d", reason ? reason : "poll", (int)serr);
    }
}

static uint32_t contacts_retry_delay_ms(xiaotai_err_t err, uint32_t attempt)
{
    if (err == XIAOTAI_ERR_BUSY) return LIVE_START_BUSY_RETRY_MS;
    coord_lock();
    const uint32_t base = s_contacts_retry_base_ms ? s_contacts_retry_base_ms : LIVE_START_CONTACTS_RETRY_BASE_MS;
    coord_unlock();
    const unsigned shift = attempt > 5U ? 5U : (unsigned)attempt;
    const uint64_t scaled = (uint64_t)base << shift;
    const uint64_t cap = base > LIVE_START_CONTACTS_RETRY_MAX_MS ? (uint64_t)base : (uint64_t)LIVE_START_CONTACTS_RETRY_MAX_MS;
    return (uint32_t)(scaled > cap ? cap : scaled);
}

static bool publish_profile(xiaotai_cloud_service_session *session)
{
    coord_lock();
    const uint32_t login_identity = s_online_identity_gen;
    const uint64_t online = s_online_gen;
    const uint32_t network = s_online_net_gen;
    coord_unlock();
    xiaotai_cloud_service_profile_fields profile = {0};
    build_profile_fields(&profile);
    xiaotai_err_t perr = XIAOTAI_FAIL;
    for (unsigned n = 0; n < 3; ++n) {
        if (n) (void)xiaotai_signal_take(&s_worker_sig, 150U * n);
        coord_lock();
        const bool stop = s_worker_stop || !s_net_up || s_net_gen != s_online_net_gen;
        coord_unlock();
        if (stop) return false;
        perr = xiaotai_cloud_service_profile(session, &profile);
        if (!perr || perr == XIAOTAI_ERR_INVALID_ARG) break;
    }
    if (perr == XIAOTAI_OK) {
        XIAOTAI_LOGI(TAG, "cloud online stage=profile ok");
    } else {
        XIAOTAI_LOGW(TAG, "cloud online stage=profile failed: err=%d", (int)perr);
    }
    /* Profile failure does not stop contact sync, but cannot confirm a trial.
     * A delayed reply must still belong to the current login and network. */
    uint64_t actual = 0U;
    const bool accepted = perr == XIAOTAI_OK && (atomic_load(&s_boot_health) & BOOT_BOUND) &&
                          login_identity != 0U && online != 0U &&
                          xiaotai_cloud_service_online_generation(session, &actual) == XIAOTAI_OK &&
                          actual == online && xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID &&
                          xiaotai_identity_generation() == login_identity;
    coord_lock();
    const bool current = !s_worker_stop && s_net_up && s_net_gen == s_online_net_gen;
    if (accepted && current && s_online_active && !s_online_stop_pending &&
        s_net_gen == network && s_online_gen == online && s_online_identity_gen == login_identity) {
        atomic_fetch_or(&s_boot_health, BOOT_PROFILE_ACCEPTED);
    }
    coord_unlock();
    return current;
}

static bool contacts_link_locked(void)
{
    return s_net_up && s_net_gen == s_online_net_gen && s_online_active &&
           !s_online_stop_pending && !s_worker_stop && !s_factory_reset_pending;
}

static xiaotai_err_t sync_contacts(xiaotai_cloud_service_session *session)
{
    coord_lock();
    const uint64_t online = contacts_link_locked() ? s_online_gen : 0U;
    const uint32_t requested = s_contacts_requested;
    const bool awaiting_snapshot = online && s_net_refresh_due_us;
    coord_unlock();
    /* Keep the book dirty. The owner wakes us after applying the real link state. */
    if (awaiting_snapshot) return XIAOTAI_ERR_BUSY;
    const uint64_t refresh = live_contacts_begin(online);
    xiaotai_cloud_service_contact *items = NULL;
    if (refresh) items = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, LIVE_START_CONTACTS_CAP, sizeof(*items));
    xiaotai_cloud_service_contact_stats stats = {0};
    xiaotai_err_t cerr = items ? xiaotai_cloud_service_contacts(session, items, LIVE_START_CONTACTS_CAP, &stats)
                               : (refresh ? XIAOTAI_ERR_NO_MEM : XIAOTAI_ERR_INVALID_STATE);
    /* Wipe legacy wx_* credentials immediately before crossing into L2 and on every return/OOM path. */
    xiaotai_live_wipe(&stats.first_wechat, sizeof stats.first_wechat);
    stats.has_first_wechat = false;

    xiaotai_cloud_service_wechat_entry *wx = NULL;
    size_t wx_count = 0U;
    if (cerr == XIAOTAI_OK && stats.wechat > 0U) {
        wx = (xiaotai_cloud_service_wechat_entry *)xiaotai_mem_calloc(
            XIAOTAI_MEM_BULK, LIVE_START_CONTACTS_CAP, sizeof(*wx));
        if (!wx) {
            cerr = XIAOTAI_ERR_NO_MEM;
        } else {
            while (wx_count < LIVE_START_CONTACTS_CAP) {
                const xiaotai_err_t werr =
                    xiaotai_cloud_service_wechat_contact_get(session, (uint16_t)wx_count, &wx[wx_count]);
                if (werr == XIAOTAI_ERR_NOT_FOUND) break;
                if (werr != XIAOTAI_OK) {
                    /* The next refresh replaces the cache. Do not publish
                     * or keep references from this partial read. */
                    cerr = werr;
                    break;
                }
                ++wx_count;
            }
        }
    }
    if (cerr == XIAOTAI_OK) {
        /* Prefilter here; commit validates the ticket under the business lock. */
        coord_lock();
        const bool current = contacts_link_locked() && s_online_gen == online;
        coord_unlock();
        cerr = current ? live_contacts_commit(refresh, items, stats.count, wx, wx_count)
                       : XIAOTAI_ERR_INVALID_STATE;
    }
    if (wx) xiaotai_mem_free(wx);
    if (items) xiaotai_mem_free(items);
    xiaotai_live_wipe(&stats.first_wechat, sizeof stats.first_wechat);

    if (cerr == XIAOTAI_OK) {
        xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(snap)};
        (void)xiaotai_ui_snapshot(&snap);
        coord_lock();
        s_contacts_completed = requested;
        s_contacts_retry_count = 0U;
        s_contacts_next_retry_us = 0;
        coord_unlock();
        XIAOTAI_LOGI(TAG,
                     "cloud online stage=contacts ok gen=%llu devices=%u wechat=%u count=%u skipped=%u dropped=%u",
                     (unsigned long long)snap.contacts_generation, (unsigned)snap.device_count,
                     (unsigned)snap.wechat_count, (unsigned)stats.count, (unsigned)stats.skipped,
                     (unsigned)stats.dropped);
        return XIAOTAI_OK;
    }

    coord_lock();
    const uint32_t attempt = s_contacts_retry_count;
    const uint32_t next_attempt = attempt < UINT32_MAX ? attempt + 1U : attempt;
    coord_unlock();
    const uint32_t delay_ms = contacts_retry_delay_ms(cerr, attempt);
    const int64_t next_us = xiaotai_time_us() + (int64_t)delay_ms * 1000LL;
    coord_lock();
    s_contacts_retry_count = next_attempt;
    s_contacts_next_retry_us = next_us;
    coord_unlock();
    XIAOTAI_LOGW(TAG, "cloud online stage=contacts failed: err=%d attempt=%lu retry_ms=%lu",
                 (int)cerr, (unsigned long)next_attempt, (unsigned long)delay_ms);
    return cerr;
}

static xiaotai_err_t stop_cloud_online_session(xiaotai_cloud_service_session *session)
{
    coord_lock();
    const bool was_active = s_online_active;
    s_online_gen = 0U;
    s_profile_dirty = false;
    s_contacts_completed = s_contacts_requested;
    s_contacts_retry_count = 0U;
    s_contacts_next_retry_us = 0;
    s_stats_log_dirty = false;
    s_online_starting = false;
    s_pending_drain_ready = false;
    s_pending_drain_gen = 0U;
    s_pending_sig_head = 0U;
    s_pending_sig_count = 0U;
    coord_unlock();

    if (was_active && session) {
        log_mqtt_stats(session, "stop");
    }

    set_cloud_online(false, 0U);
    (void)xiaotai_live_set_resident(false);
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    /* Online worker only, outside the owner and coordinator locks. The
     * request can still be between admission and recognition_open. */
    live_local_sound_pause();
    /* The worker already schedules stop retries on BUSY. Keep ownership
     * until recognition has released the session, including shutdown. */
    if (!live_local_sound_idle()) {
        coord_lock();
        s_online_stop_pending = true;
        coord_unlock();
        return XIAOTAI_ERR_BUSY;
    }
#endif

    xiaotai_err_t err = XIAOTAI_OK;
    if (session) {
        err = xiaotai_cloud_service_online_stop(session);
    }

    coord_lock();
    s_online_active = false;
    s_online_net_gen = 0U;
    s_online_stop_pending = (err != XIAOTAI_OK);
    coord_unlock();
    return err;
}

/* Always runs strictly on the framework owner task, serialized with
 * on_call_signal_event(). Never clears s_online_starting until every buffered
 * signal has been synchronously delivered in strict arrival FIFO order. */
static void drain_pending_signals_on_owner(void)
{
    for (;;) {
        coord_lock();
        if (!s_online_starting || !s_pending_drain_ready) {
            coord_unlock();
            return;
        }
        if (s_pending_sig_count == 0U) {
            s_online_starting = false;
            s_pending_drain_ready = false;
            s_pending_drain_gen = 0U;
            coord_unlock();
            return;
        }
        const pending_signal_t sig = s_pending_signals[s_pending_sig_head];
        s_pending_sig_head = (s_pending_sig_head + 1U) % LIVE_START_PENDING_SIG_CAP;
        --s_pending_sig_count;
        const uint64_t expected_gen = s_pending_drain_gen;
        coord_unlock();
        if (sig.kind != DEVICE_SIGNAL || expected_gen == 0U || sig.device.online_generation == expected_gen) {
            deliver_signal(&sig);
        }
    }
}

static void owner_drain_pending_signals(void *ctx)
{
    (void)ctx;
    drain_pending_signals_on_owner();
}

static void handle_bound_receipt_busy(void)
{
    if (xiaotai_live_binding_close_pending()) {
        (void)xiaotai_live_binding_close_bound();
        return;
    }

    xiaotai_ui_binding_t b = {0};
    if (xiaotai_live_binding_state(&b) != XIAOTAI_OK) return;
    if (b.state != XIAOTAI_UI_BOUND || b.delivery == XIAOTAI_UI_DELIVERY_CONFIRMED) return;
    if (xiaotai_live_binding_wait_idle(0U) != XIAOTAI_OK) return;

    coord_lock();
    const bool already_retried = s_bind_auto_retried;
    if (!already_retried && b.delivery == XIAOTAI_UI_DELIVERY_NOT_SENT && b.generation != 0U) {
        s_bind_auto_retried = true;
        s_pending_retry_gen = b.generation;
    }
    coord_unlock();

    if (!already_retried && b.delivery == XIAOTAI_UI_DELIVERY_NOT_SENT && b.generation != 0U) {
        if (xiaotai_run(owner_retry_bind_receipt, NULL) != XIAOTAI_OK) {
            (void)xiaotai_live_binding_close_bound();
        }
    } else {
        /* Both UNKNOWN (e.g. dropped PUBACK after auto-retry) and repeated NOT_SENT
         * cleanly close guest binding without ever forging CONFIRMED. */
        (void)xiaotai_live_binding_close_bound();
    }
}

static uint32_t rebind_pending(void)
{
    coord_lock();
    const uint32_t gen = s_rebind_gen;
    coord_unlock();
    return gen == xiaotai_identity_generation() ? gen : 0U;
}

/* Serialize invalidation with notification copies on the owner. The login
 * worker may have observed 410 while a previous BOUND was still in flight. */
static void owner_enter_rebind(void *ctx)
{
    (void)ctx;
    coord_lock();
    const bool enter = s_rebind_transition == REBIND_POSTED && !s_worker_stop && !s_factory_reset_pending;
    if (!enter && s_rebind_transition == REBIND_POSTED) s_rebind_transition = REBIND_NEEDED;
    coord_unlock();
    if (!enter) return;
    if (rebind_pending() && xiaotai_live_binding_mark_unbound() != XIAOTAI_OK) {
        coord_lock();
        s_rebind_transition = REBIND_NEEDED;
        coord_unlock();
        return;
    }
    const bool pending = rebind_pending() != 0U;
    if (pending) {
        set_cloud_online(false, 0U);
        (void)xiaotai_live_set_resident(false);
        (void)xiaotai_live_set_device_id("");
        const xiaotai_ui_binding_t unbound = {.state = (uint8_t)XIAOTAI_UI_UNBOUND};
        (void)xiaotai_live_set_binding(&unbound);
    }
    coord_lock();
    if (pending) {
        s_bind_started = false;
        s_bind_auto_retried = false;
        bind_retry_clear_locked();
        s_online_next_retry_us = 0;
        s_online_retry_net_gen = 0U;
    }
    s_rebind_transition = REBIND_IDLE;
    coord_unlock();
    wake_worker();
}

static xiaotai_err_t bring_cloud_online(xiaotai_cloud_service_session *session,
                                        const uint8_t mac[XIAOTAI_IDENTITY_MAC_BYTES], uint32_t net_gen,
                                        bool *login_unbound, uint32_t *login_id_gen)
{
    if (login_unbound) *login_unbound = false;
    if (login_id_gen) *login_id_gen = 0U;
    (void)xiaotai_live_start_bind_fingerprint(mac);
    if (!ensure_clock_synced()) {
        coord_lock();
        const bool stopping = s_worker_stop || !s_net_up;
        coord_unlock();
        const xiaotai_err_t cerr = stopping ? XIAOTAI_ERR_INVALID_STATE : XIAOTAI_ERR_TIMEOUT;
        XIAOTAI_LOGW(TAG, "cloud online stage=clock_sync failed: err=%d", (int)cerr);
        return cerr;
    }
    XIAOTAI_LOGI(TAG, "cloud online stage=clock_sync ok");

    const uint32_t id_gen_before = xiaotai_identity_generation();
    xiaotai_identity_t id = {0};
    xiaotai_err_t err = xiaotai_identity_get(&id);
    const uint32_t id_gen_after = xiaotai_identity_generation();
    if (err != XIAOTAI_OK) {
        xiaotai_identity_wipe(&id, sizeof(id));
        XIAOTAI_LOGW(TAG, "cloud online stage=identity failed: err=%d", (int)err);
        return err;
    }
    const uint32_t id_gen = (id_gen_before == id_gen_after) ? id_gen_before : 0U;
    (void)xiaotai_live_set_device_id(id.device_id);
    XIAOTAI_LOGI(TAG, "cloud online stage=identity ok");

    xiaotai_cloud_service_login_fields login = {0};
    copy_bounded(login.identity.device_id, sizeof(login.identity.device_id), id.device_id);
    copy_bounded(login.identity.device_key, sizeof(login.identity.device_key), id.device_key);
    err = xiaotai_identity_fingerprint(mac, login.fingerprint, sizeof(login.fingerprint));

    char client_id[XIAOTAI_IDENTITY_CLIENT_ID_MAX + 1U] = {0};
    if (err == XIAOTAI_OK) {
        err = xiaotai_identity_client_id(mac, client_id, sizeof(client_id));
    }
    xiaotai_identity_wipe(&id, sizeof(id));

    bool login_called = false;
    if (err == XIAOTAI_OK) {
        login_called = true;
        err = xiaotai_cloud_service_session_login_with_client_id(
            session, &login, client_id[0] ? client_id : NULL, LIVE_START_HTTP_TIMEOUT_MS);
    }
    xiaotai_cloud_service_identity_clear(&login.identity);
    xiaotai_identity_wipe(&login, sizeof(login));
    xiaotai_identity_wipe(client_id, sizeof(client_id));
    if (err != XIAOTAI_OK) {
        if (err == XIAOTAI_ERR_BUSY) {
            handle_bound_receipt_busy();
        } else if (login_called && err == XIAOTAI_ERR_NOT_FOUND) {
            if (login_unbound) *login_unbound = true;
            if (login_id_gen) *login_id_gen = id_gen;
            XIAOTAI_LOGW(TAG, "cloud online stage=login unbound (410/6006); signed rebind required");
            return err;
        }
        XIAOTAI_LOGW(TAG, "cloud online stage=login failed: err=%d", (int)err);
        return err;
    }
    XIAOTAI_LOGI(TAG, "cloud online stage=login ok");

    /* Buffer any call signals emitted while online_start is connecting so the
     * opening window never drops the first incoming packet. */
    coord_lock();
    s_online_starting = true;
    s_pending_drain_ready = false;
    s_pending_drain_gen = 0U;
    s_pending_sig_head = 0U;
    s_pending_sig_count = 0U;
    coord_unlock();

    err = xiaotai_cloud_service_online_start(session, LIVE_START_ONLINE_TIMEOUT_MS);
    if (err != XIAOTAI_OK) {
        coord_lock();
        s_online_starting = false;
        s_pending_drain_ready = false;
        s_pending_drain_gen = 0U;
        s_pending_sig_head = 0U;
        s_pending_sig_count = 0U;
        coord_unlock();
        set_cloud_online(false, 0U);
        if (xiaotai_cloud_service_online_stop(session) != XIAOTAI_OK) {
            coord_lock();
            s_online_stop_pending = true;
            coord_unlock();
        }
        XIAOTAI_LOGW(TAG, "cloud online stage=online_start failed: err=%d", (int)err);
        return err;
    }

    uint64_t online_gen = 0U;
    xiaotai_err_t gen_err = XIAOTAI_ERR_BUSY;
    for (;;) {
        coord_lock();
        const bool abort_wait = s_worker_stop || !s_net_up;
        coord_unlock();
        if (abort_wait) {
            gen_err = XIAOTAI_ERR_INVALID_STATE;
            break;
        }
        online_gen = 0U;
        gen_err = xiaotai_cloud_service_online_generation(session, &online_gen);
        if (gen_err == XIAOTAI_OK && online_gen != 0U) break;
        if (gen_err != XIAOTAI_ERR_BUSY) {
            if (gen_err == XIAOTAI_OK) gen_err = XIAOTAI_ERR_INVALID_STATE;
            break;
        }
        (void)xiaotai_signal_take(&s_worker_sig, LIVE_START_BUSY_RETRY_MS);
    }
    if (gen_err != XIAOTAI_OK || online_gen == 0U) {
        XIAOTAI_LOGW(TAG, "cloud online stage=online_generation failed: err=%d", (int)gen_err);
        (void)stop_cloud_online_session(session);
        return gen_err;
    }

    /* Arm online generation in L2 IMMEDIATELY (before HTTP /profile & /contacts),
     * keep s_online_starting active until the owner task synchronously drains all
     * buffered handshake signals in strict FIFO order. */
    set_cloud_online(true, online_gen);
    XIAOTAI_LOGI(TAG, "cloud online stage=online_start ok gen=%llu", (unsigned long long)online_gen);
    log_mqtt_stats(session, "online_start");

    coord_lock();
    s_online_active = true;
    s_online_stop_pending = false;
    s_online_net_gen = net_gen;
    s_online_gen = online_gen;
    s_online_identity_gen = id_gen;
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    if (!s_factory_reset_pending && !s_worker_stop) live_local_sound_resume();
#endif
    s_pending_drain_gen = online_gen;
    s_pending_drain_ready = true;
    s_profile_dirty = false;
    ++s_contacts_requested;
    s_contacts_retry_count = 0U;
    s_contacts_next_retry_us = 0;
    s_stats_log_dirty = false;
    coord_unlock();

    if (xiaotai_run(owner_drain_pending_signals, NULL) != XIAOTAI_OK) {
        coord_lock();
        s_online_starting = false;
        s_pending_drain_ready = false;
        s_pending_drain_gen = 0U;
        s_pending_sig_head = 0U;
        s_pending_sig_count = 0U;
        coord_unlock();
    }

    if (!publish_profile(session)) return XIAOTAI_ERR_INVALID_STATE;
    (void)sync_contacts(session);
    (void)xiaotai_live_set_resident(true);
    return XIAOTAI_OK;
}

static void live_online_worker(void *arg)
{
    xiaotai_cloud_service_session *session = (xiaotai_cloud_service_session *)arg;
    for (;;) {
        coord_lock();
        const bool stopping = s_worker_stop;
        const bool net_up = s_net_up;
        const uint32_t net_gen = s_net_gen;
        const bool refresh_net = s_net_refresh_due_us != 0;
        const uint32_t idle_wait = refresh_net ? LIVE_START_BUSY_RETRY_MS : XIAOTAI_WAIT_FOREVER;
        const bool mac_valid = s_mac_valid;
        uint8_t mac[XIAOTAI_IDENTITY_MAC_BYTES];
        memcpy(mac, s_mac, sizeof(mac));
        const bool online_active = s_online_active;
        const bool online_stop_pending = s_online_stop_pending;
        const uint32_t online_net_gen = s_online_net_gen;
        const int64_t online_next_retry_us = s_online_next_retry_us;
        const uint32_t online_retry_net_gen = s_online_retry_net_gen;
        const bool profile_dirty = s_profile_dirty;
        const bool contacts_dirty = s_contacts_requested != s_contacts_completed;
        const int64_t contacts_next_us = s_contacts_next_retry_us;
        const bool stats_log_dirty = s_stats_log_dirty;
        const bool bind_started = s_bind_started;
        const int64_t bind_next_retry_us = s_bind_next_retry_us;
        const bool bind_cancelled = s_bind_cancelled;
        const bool factory_reset_pending = s_factory_reset_pending;
        const bool factory_reset_finish_pending = s_factory_reset_finish_pending;
        const uint32_t factory_reset_gen = s_factory_reset_gen;
        const bool rebind_transition = s_rebind_transition;
        coord_unlock();

        if (stopping) {
            if (online_active || online_stop_pending) {
                (void)stop_cloud_online_session(session);
            }
            break;
        }

        if (factory_reset_pending) {
            /* Always prioritize delivering owner_finish_factory_reset ahead of
             * online_stop retries so a persistently failing online_stop can
             * never starve UNBOUND publication, restart, or restart_hold release. */
            if (factory_reset_finish_pending) {
                const xiaotai_err_t qerr =
                    xiaotai_run(owner_finish_factory_reset, (void *)(uintptr_t)factory_reset_gen);
                if (qerr == XIAOTAI_OK) {
                    coord_lock();
                    if (s_factory_reset_gen == factory_reset_gen) {
                        s_factory_reset_finish_pending = false;
                    }
                    coord_unlock();
                    (void)xiaotai_signal_take(&s_worker_sig, XIAOTAI_WAIT_FOREVER);
                    continue;
                }
                bool exhaust = (qerr != XIAOTAI_ERR_NO_MEM);
                bool release_hold = false;
                xiaotai_err_t erase_err = XIAOTAI_FAIL;
                coord_lock();
                if (s_factory_reset_gen == factory_reset_gen && s_factory_reset_finish_pending) {
                    ++s_factory_reset_finish_retries;
                    if (s_factory_reset_finish_retries >= LIVE_START_FACTORY_RESET_OWNER_RETRY_MAX) {
                        exhaust = true;
                    }
                    if (exhaust) {
                        erase_err = s_factory_reset_erase_err;
                        s_factory_reset_finish_pending = false;
                        s_factory_reset_pending = false;
                        s_factory_reset_phase = FR_PHASE_IDLE;
                        release_hold = s_factory_reset_hold;
                        s_factory_reset_hold = false;
                    }
                } else {
                    exhaust = false;
                }
                coord_unlock();
                if (exhaust) {
                    XIAOTAI_LOGE(TAG, "factory reset owner finish delivery exhausted: qerr=%d erase_err=%d",
                                 (int)qerr, (int)erase_err);
                    if (erase_err == XIAOTAI_OK) {
                        const xiaotai_ui_binding_t unbound = {.state = (uint8_t)XIAOTAI_UI_UNBOUND};
                        (void)xiaotai_live_set_binding(&unbound);
                        xiaotai_identity_publish_restart_erase();
                        if (release_hold) xiaotai_restart_release();
                        xiaotai_args_t rargs = {0};
                        copy_bounded(rargs.text, sizeof(rargs.text), XIAOTAI_QUIESCE_BINDING);
                        if (xiaotai_intent_post(XIAOTAI_INTENT_SYSTEM_RESTART, &rargs) != XIAOTAI_OK) {
                            void (*volatile restart_fn)(void) = xiaotai_restart;
                            coord_lock();
                            s_worker_running = false;
                            coord_unlock();
                            xiaotai_signal_give(&s_worker_done);
                            restart_fn();
                            xiaotai_task_exit();
                        }
                    } else {
                        xiaotai_live_notify_system_reset_failed();
                        if (release_hold) xiaotai_restart_release();
                    }
                    continue;
                }
                (void)xiaotai_signal_take(&s_worker_sig, LIVE_START_FACTORY_RESET_OWNER_RETRY_MS);
                continue;
            }
            if (online_active || online_stop_pending) {
                coord_lock();
                const bool can_retry_stop = s_factory_reset_stop_retries < LIVE_START_FACTORY_RESET_STOP_RETRY_MAX;
                if (can_retry_stop) ++s_factory_reset_stop_retries;
                coord_unlock();
                if (can_retry_stop && stop_cloud_online_session(session) != XIAOTAI_OK) {
                    (void)xiaotai_signal_take(&s_worker_sig, LIVE_START_BUSY_RETRY_MS);
                    continue;
                }
                if (!can_retry_stop) {
                    XIAOTAI_LOGW(TAG, "factory reset: online_stop retries exhausted; proceeding without waiting");
                    coord_lock();
                    s_online_active = false;
                    s_online_stop_pending = false;
                    coord_unlock();
                }
            }
            (void)xiaotai_signal_take(&s_worker_sig, XIAOTAI_WAIT_FOREVER);
            continue;
        }

        if (rebind_transition) {
            coord_lock();
            const bool post = s_rebind_transition == REBIND_NEEDED;
            if (post) s_rebind_transition = REBIND_POSTED;
            coord_unlock();
            if (post && xiaotai_run(owner_enter_rebind, NULL) != XIAOTAI_OK) {
                coord_lock();
                s_rebind_transition = REBIND_NEEDED;
                coord_unlock();
            }
            (void)xiaotai_signal_take(&s_worker_sig, LIVE_START_BUSY_RETRY_MS);
            continue;
        }

        if (refresh_net) retry_net_refresh();
        if (online_stop_pending) {
            if (stop_cloud_online_session(session) != XIAOTAI_OK) {
                (void)xiaotai_signal_take(&s_worker_sig, LIVE_START_BUSY_RETRY_MS);
            }
            continue;
        }

        if (!net_up) {
            if (online_active) {
                if (stop_cloud_online_session(session) != XIAOTAI_OK) {
                    (void)xiaotai_signal_take(&s_worker_sig, LIVE_START_BUSY_RETRY_MS);
                }
                continue;
            }
            (void)xiaotai_signal_take(&s_worker_sig, idle_wait);
            continue;
        }

        if (!mac_valid || !session) {
            (void)xiaotai_signal_take(&s_worker_sig, idle_wait);
            continue;
        }

        /* Network generation changed while online: stop old online session first. */
        if (online_active && net_gen != 0U && net_gen != online_net_gen) {
            if (stop_cloud_online_session(session) != XIAOTAI_OK) {
                (void)xiaotai_signal_take(&s_worker_sig, LIVE_START_BUSY_RETRY_MS);
            }
            continue;
        }

        const xiaotai_identity_state_t id_state = xiaotai_identity_state();
        if (id_state == XIAOTAI_IDENTITY_ABSENT || id_state == XIAOTAI_IDENTITY_INCOMPLETE ||
            (id_state == XIAOTAI_IDENTITY_VALID && rebind_pending())) {
            if (online_active) {
                if (stop_cloud_online_session(session) != XIAOTAI_OK) {
                    (void)xiaotai_signal_take(&s_worker_sig, LIVE_START_BUSY_RETRY_MS);
                }
                continue;
            }
            if (!bind_started && !bind_cancelled) {
                const int64_t bind_wait_us = bind_next_retry_us - xiaotai_time_us();
                if (bind_next_retry_us != 0 && bind_wait_us > 0) {
                    const uint32_t ms = (uint32_t)((bind_wait_us + 999LL) / 1000LL);
                    (void)xiaotai_signal_take(&s_worker_sig, ms < idle_wait ? ms : idle_wait);
                    continue;
                }
                const xiaotai_err_t cfg_err = xiaotai_live_start_bind_fingerprint(mac);
                if (cfg_err == XIAOTAI_OK) {
                    /* The UI may already be unbound and its callback may still
                     * be queued. Allocate above every admitted manual retry. */
                    const uint64_t cur_gen = xiaotai_live_binding_last_generation();
                    coord_lock();
                    if (cur_gen > s_bind_gen) s_bind_gen = cur_gen;
                    ++s_bind_gen;
                    if (s_bind_gen == 0U) s_bind_gen = 1U;
                    s_bind_started = true;
                    s_pending_bind_gen = s_bind_gen;
                    coord_unlock();
                    if (xiaotai_run(owner_trigger_first_bind, NULL) != XIAOTAI_OK) {
                        coord_lock();
                        s_bind_started = false;
                        s_pending_bind_gen = 0U;
                        coord_unlock();
                        (void)xiaotai_signal_take(&s_worker_sig, LIVE_START_RETRY_MS);
                        continue;
                    }
                } else if (cfg_err != XIAOTAI_ERR_BUSY) {
                    (void)xiaotai_signal_take(&s_worker_sig, LIVE_START_RETRY_MS);
                    continue;
                }
            }
            (void)xiaotai_signal_take(&s_worker_sig, idle_wait);
            continue;
        }

        if (id_state != XIAOTAI_IDENTITY_VALID) {
            (void)xiaotai_signal_take(&s_worker_sig, idle_wait);
            continue;
        }

        if (!online_active) {
            if (online_next_retry_us > 0 && online_retry_net_gen == net_gen) {
                const int64_t now = xiaotai_time_us();
                if (now < online_next_retry_us) {
                    const int64_t rem_ms = (online_next_retry_us - now + 999LL) / 1000LL;
                    const uint32_t wait_ms = rem_ms > 0LL ? (uint32_t)rem_ms : 1U;
                    (void)xiaotai_signal_take(&s_worker_sig, wait_ms < idle_wait ? wait_ms : idle_wait);
                    continue;
                }
            }
            coord_lock();
            s_online_next_retry_us = 0;
            s_online_retry_net_gen = 0U;
            coord_unlock();

            bool login_unbound = false;
            uint32_t login_id_gen = 0U;
            const xiaotai_err_t oerr = bring_cloud_online(session, mac, net_gen, &login_unbound, &login_id_gen);
            if (oerr != XIAOTAI_OK) {
                if (login_unbound) {
                    const uint64_t prior_bind = xiaotai_live_binding_last_generation();
                    const bool same_valid_id = (xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID &&
                                                xiaotai_identity_generation() == login_id_gen);
                    coord_lock();
                    const bool same_link = s_net_up && s_net_gen == net_gen && s_mac_valid &&
                                           !memcmp(s_mac, mac, sizeof s_mac);
                    if (same_link && same_valid_id && login_id_gen && !s_worker_stop && !s_factory_reset_pending) {
                        s_rebind_gen = xiaotai_identity_generation_advance();
                        s_rebind_after_bind_gen = prior_bind;
                        s_rebind_transition = REBIND_NEEDED;
                    }
                    coord_unlock();
                    continue;
                }
                const uint32_t wait_ms = (oerr == XIAOTAI_ERR_BUSY) ? LIVE_START_BUSY_RETRY_MS : LIVE_START_RETRY_MS;
                XIAOTAI_LOGW(TAG, "cloud online retry scheduled: err=%d retry_ms=%lu", (int)oerr,
                             (unsigned long)wait_ms);
                coord_lock();
                if (!s_worker_stop && s_net_up && s_net_gen == net_gen) {
                    s_online_next_retry_us = xiaotai_time_us() + (int64_t)wait_ms * 1000LL;
                    s_online_retry_net_gen = net_gen;
                }
                coord_unlock();
                continue;
            }
            continue;
        }

        if (profile_dirty) {
            uint64_t online_gen = 0U;
            const xiaotai_err_t gerr = xiaotai_cloud_service_online_generation(session, &online_gen);
            if (gerr == XIAOTAI_ERR_BUSY) {
                (void)xiaotai_signal_take(&s_worker_sig, LIVE_START_BUSY_RETRY_MS);
                continue;
            }
            coord_lock();
            s_profile_dirty = false;
            s_stats_log_dirty = false;
            if (gerr == XIAOTAI_OK && online_gen != 0U) {
                s_online_gen = online_gen;
                ++s_contacts_requested;
                s_contacts_retry_count = 0U;
                s_contacts_next_retry_us = 0;
            }
            coord_unlock();
            if (gerr == XIAOTAI_OK && online_gen != 0U) {
                set_cloud_online(true, online_gen);
                log_mqtt_stats(session, "presence_reconnect");
                if (publish_profile(session)) (void)sync_contacts(session);
            }
            continue;
        }

        if (stats_log_dirty) {
            coord_lock();
            s_stats_log_dirty = false;
            coord_unlock();
            log_mqtt_stats(session, "presence");
            continue;
        }

        if (contacts_dirty && !refresh_net) {
            const int64_t now = xiaotai_time_us();
            if (now >= contacts_next_us) {
                (void)sync_contacts(session);
                continue;
            }
            const int64_t rem_ms = (contacts_next_us - now + 999LL) / 1000LL;
            const uint32_t wait_ms = rem_ms > 0LL ? (uint32_t)rem_ms : 1U;
            (void)xiaotai_signal_take(&s_worker_sig, wait_ms);
            continue;
        }

        (void)xiaotai_signal_take(&s_worker_sig, idle_wait);
    }

    coord_lock();
    s_worker_running = false;
    coord_unlock();
    xiaotai_signal_give(&s_worker_done);
    xiaotai_task_exit();
}

static void stop_online_worker(void)
{
    if (!atomic_load(&s_sync_ready)) return;
    coord_lock();
    s_worker_stop = true;
    net_refresh_locked(false);
    bool running = s_worker_running;
    coord_unlock();
    if (running) live_contacts_cancel();
    /* Wait until the worker genuinely exits before any session teardown (zero UAF). */
    while (running) {
        xiaotai_signal_give(&s_worker_sig);
        (void)xiaotai_signal_take(&s_worker_done, 200U);
        coord_lock();
        running = s_worker_running;
        coord_unlock();
    }
    coord_lock();
    s_worker_stop = false;
    s_net_up = false;
    s_net_gen = 0U;
    net_refresh_locked(false);
    s_mac_valid = false;
    memset(s_mac, 0, sizeof(s_mac));
    s_online_active = false;
    s_online_starting = false;
    s_pending_drain_ready = false;
    s_online_net_gen = 0U;
    s_online_gen = 0U;
    s_pending_drain_gen = 0U;
    s_online_next_retry_us = 0;
    s_online_retry_net_gen = 0U;
    s_profile_dirty = false;
    s_contacts_completed = s_contacts_requested;
    s_contacts_retry_count = 0U;
    s_contacts_next_retry_us = 0;
    s_stats_log_dirty = false;
    s_pending_sig_head = 0U;
    s_pending_sig_count = 0U;
    s_bind_started = false;
    s_bind_auto_retried = false;
    bind_retry_clear_locked();
    s_bind_failed_gen = 0U;
    s_pending_bind_gen = 0U;
    s_pending_retry_gen = 0U;
    ++s_factory_reset_gen;
    if (s_factory_reset_gen == 0U || s_factory_reset_gen > 0x7FFFFFFFU) s_factory_reset_gen = 1U;
    s_factory_reset_pending = false;
    s_factory_reset_finish_pending = false;
    s_factory_reset_phase = FR_PHASE_IDLE;
    s_factory_reset_finish_retries = 0U;
    s_factory_reset_stop_retries = 0U;
    const uint32_t cancel_tid = s_factory_reset_timer;
    s_factory_reset_timer = 0U;
    const bool release_reset_hold = s_factory_reset_hold;
    s_factory_reset_hold = false;
    s_factory_reset_erase_err = XIAOTAI_OK;
    s_rebind_gen = 0U;
    s_rebind_after_bind_gen = 0U;
    s_rebind_transition = REBIND_IDLE;
    coord_unlock();
    if (cancel_tid != 0U && xiaotai_on_owner()) xiaotai_timer_cancel(cancel_tid);
    if (release_reset_hold) xiaotai_restart_release();
}

static void on_net_up_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    refresh_views(NULL);
    const xiaotai_err_t err = xiaotai_live_refresh_net_snapshot();
    xiaotai_media_video_capabilities_t caps = {0};
    if (live_video_capabilities(&caps) != XIAOTAI_MEDIA_OK)
        caps = (xiaotai_media_video_capabilities_t){0};
    live_set_video_caps(caps);
    coord_lock();
    s_video = caps;
    const bool was_up = s_net_up;
    const uint32_t old_gen = s_net_gen;
    s_net_up = true;
    if (event && event->args.value > 0) {
        s_net_gen = (uint32_t)event->args.value;
    }
    net_refresh_locked(err == XIAOTAI_ERR_BUSY);
    if (!was_up || s_net_gen != old_gen) {
        s_online_next_retry_us = 0;
        s_online_retry_net_gen = 0U;
        bind_retry_clear_locked();
    }
    const bool replaced = s_online_active && s_net_gen != s_online_net_gen;
    coord_unlock();
    if (replaced) live_contacts_cancel();
    wake_worker();
}

static void on_net_mac_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!event || !event->data || event->size != XIAOTAI_IDENTITY_MAC_BYTES) return;
    coord_lock();
    if (s_mac_valid && memcmp(s_mac, event->data, sizeof s_mac)) s_rebind_gen = 0U;
    memcpy(s_mac, event->data, XIAOTAI_IDENTITY_MAC_BYTES);
    s_mac_valid = true;
    if (event->args.value > 0 && (uint32_t)event->args.value != s_net_gen) {
        s_net_gen = (uint32_t)event->args.value;
        net_refresh_locked(false);
    }
    /* A new link's MAC may arrive before net.up, without an intervening
     * offline snapshot. Retire any fetch still on the old link. */
    const bool replaced = s_online_active && s_net_gen != s_online_net_gen;
    coord_unlock();
    if (replaced) live_contacts_cancel();
    wake_worker();
}

static void on_net_down_event(const xiaotai_event_t *event, void *ctx)
{
    (void)event;
    (void)ctx;
    refresh_views(NULL);
    const xiaotai_err_t err = xiaotai_live_refresh_net_snapshot();
    coord_lock();
    s_net_up = false;
    net_refresh_locked(err == XIAOTAI_ERR_BUSY);
    s_online_next_retry_us = 0;
    s_online_retry_net_gen = 0U;
    coord_unlock();
    live_contacts_cancel();
    wake_worker();
}

static void on_net_provision_event(const xiaotai_event_t *event, void *ctx)
{
    (void)event;
    (void)ctx;
    const xiaotai_err_t err = xiaotai_live_refresh_net_snapshot();
    coord_lock();
    net_refresh_locked(err == XIAOTAI_ERR_BUSY);
    coord_unlock();
    wake_worker();
}

static void on_call_signal_event(const xiaotai_event_t *event, void *ctx)
{
    if (!event || !event->data) return;
    pending_signal_t sig = {.kind = (uintptr_t)ctx};
    if (sig.kind == VOIP_SIGNAL && event->size == sizeof sig.voip)
        memcpy(&sig.voip, event->data, sizeof sig.voip);
    else if (sig.kind == ROOM_SIGNAL && event->size == sizeof sig.room)
        memcpy(&sig.room, event->data, sizeof sig.room);
    else if (sig.kind == DEVICE_SIGNAL && event->size == sizeof sig.device)
        memcpy(&sig.device, event->data, sizeof sig.device);
    else return;
    coord_lock();
    if (s_online_starting) {
        if (s_pending_drain_ready) {
            /* online_gen is already armed: drain all earlier buffered handshake
             * signals synchronously on this owner task FIRST so no later signal
             * (e.g. CANCEL) can overtake an earlier buffered signal (e.g. INCOMING). */
            coord_unlock();
            drain_pending_signals_on_owner();
            deliver_signal(&sig);
            return;
        }
        if (s_pending_sig_count < LIVE_START_PENDING_SIG_CAP) {
            const size_t tail = (s_pending_sig_head + s_pending_sig_count) % LIVE_START_PENDING_SIG_CAP;
            s_pending_signals[tail] = sig;
            ++s_pending_sig_count;
        }
        coord_unlock();
        return;
    }
    coord_unlock();
    deliver_signal(&sig);
}

static void on_rtc_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!event || !event->data || event->size != sizeof(xiaotai_cloud_service_rtc_event)) return;
    xiaotai_cloud_service_rtc_event ev;
    memcpy(&ev, event->data, sizeof(ev));
    (void)xiaotai_live_feed_rtc_event(&ev);
}

static void on_rtc_command_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!event || !event->data || event->size != sizeof(xiaotai_cloud_service_rtc_command_event)) return;
    xiaotai_cloud_service_rtc_command_event *ev =
        (xiaotai_cloud_service_rtc_command_event *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof(*ev));
    if (!ev) return;
    memcpy(ev, event->data, sizeof(*ev));
    (void)xiaotai_live_feed_rtc_command(ev);
    xiaotai_live_wipe(ev, sizeof(*ev));
    xiaotai_mem_free(ev);
}

static void on_rtc_key_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!event || !event->data || event->size != sizeof(xiaotai_cloud_service_rtc_key_event)) return;
    xiaotai_cloud_service_rtc_key_event ev;
    memcpy(&ev, event->data, sizeof(ev));
    if (ev.generation == 0U) return;
    (void)xiaotai_media_request_key(ev.generation);
}

static void on_presence_changed_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!event) return;
    if (event->args.value == 0) {
        XIAOTAI_LOGW(TAG, "cloud mqtt disconnected (presence.changed=0)");
        set_cloud_online(false, 0U);
        bool wake = false;
        coord_lock();
        if (s_online_active) {
            s_stats_log_dirty = true;
            wake = true;
        }
        coord_unlock();
        if (wake) wake_worker();
        return;
    }
    coord_lock();
    const bool active = s_online_active;
    const uint64_t online_gen = s_online_gen;
    if (active) s_profile_dirty = true;
    coord_unlock();
    if (active) {
        if (online_gen != 0U) {
            set_cloud_online(true, online_gen);
        }
        wake_worker();
    }
}

static void on_presence_heartbeat_event(const xiaotai_event_t *event, void *ctx)
{
    (void)event;
    (void)ctx;
    refresh_diagnostics();
    coord_lock();
    const bool active = s_online_active;
    if (active) s_stats_log_dirty = true;
    coord_unlock();
    if (active) wake_worker();
}

static xiaotai_err_t live_bind_action_bridge(uint8_t action, uint64_t generation, bool from_external,
                                             void *ctx)
{
    (void)ctx;
    return xiaotai_live_binding_action(action, generation, from_external);
}

static xiaotai_err_t request_contacts_refresh(uint64_t generation)
{
    coord_lock();
    const bool active = contacts_link_locked() && (!generation || generation == s_online_gen);
    if (active) {
        ++s_contacts_requested;
        s_contacts_next_retry_us = 0;
    }
    coord_unlock();
    if (active) wake_worker();
    return active ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_STATE;
}

static xiaotai_err_t live_contacts_refresh_bridge(void *ctx)
{
    (void)ctx;
    return request_contacts_refresh(0U);
}

static void on_contacts_updated(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    xiaotai_cloud_service_contacts_updated update;
    if (!event || !event->data || event->size != sizeof update) return;
    memcpy(&update, event->data, sizeof update);
    if (update.online_generation && xiaotai_live_cloud_online())
        (void)request_contacts_refresh(update.online_generation);
}

static void cancel_pending_bind(void)
{
    xiaotai_ui_binding_t b = {0};
    if (xiaotai_live_binding_state(&b) == XIAOTAI_OK && b.generation != 0U &&
        (b.state == XIAOTAI_UI_BIND_WAITING || b.state == XIAOTAI_UI_BIND_PENDING_CONFIRM)) {
        (void)xiaotai_live_binding_action(XIAOTAI_UI_BIND_CANCEL, b.generation, false);
    }
}

static xiaotai_err_t live_reprovision_bridge(void *ctx)
{
    (void)ctx;
    /* Route through the L4a local-only framework intent registered by
     * net/src/live_network.c (forgets stored Wi-Fi credentials and enters
     * provisioning without erasing bound device identity). */
    const xiaotai_args_t args = {.value = 0};
    const xiaotai_err_t err = xiaotai_intent_post("net.live.reprovision", &args);
    if (!err) cancel_pending_bind();
    return err;
}

static void abort_factory_reset_owner(uint32_t gen, const char *stage, xiaotai_err_t err)
{
    uint32_t tid = 0U;
    bool release_hold = false;
    bool matched = false;
    coord_lock();
    if (s_factory_reset_pending && s_factory_reset_gen == gen) {
        matched = true;
        s_factory_reset_pending = false;
        s_factory_reset_finish_pending = false;
        s_factory_reset_phase = FR_PHASE_IDLE;
        s_factory_reset_finish_retries = 0U;
        s_factory_reset_stop_retries = 0U;
        tid = s_factory_reset_timer;
        s_factory_reset_timer = 0U;
        release_hold = s_factory_reset_hold;
        s_factory_reset_hold = false;
    }
    coord_unlock();
    if (!matched) return;
    if (tid != 0U && xiaotai_on_owner()) xiaotai_timer_cancel(tid);
    XIAOTAI_LOGE(TAG, "factory reset aborted at stage=%s: err=%d", stage ? stage : "?", (int)err);
    xiaotai_live_notify_system_reset_failed();
    if (release_hold) xiaotai_restart_release();
    wake_worker();
}

static void owner_finish_factory_reset(void *ctx)
{
    const uint32_t gen = (uint32_t)(uintptr_t)ctx;
    coord_lock();
    if (!s_factory_reset_pending || s_factory_reset_gen != gen ||
        s_factory_reset_phase != FR_PHASE_WAIT_OWNER_FINISH) {
        coord_unlock();
        return;
    }
    s_factory_reset_finish_pending = false;
    s_factory_reset_phase = FR_PHASE_DONE;
    const xiaotai_err_t erase_err = s_factory_reset_erase_err;
    const bool release_hold = s_factory_reset_hold;
    s_factory_reset_hold = false;
    if (erase_err != XIAOTAI_OK) {
        s_factory_reset_pending = false;
        s_factory_reset_phase = FR_PHASE_IDLE;
    }
    coord_unlock();

    if (erase_err == XIAOTAI_OK) {
        const xiaotai_ui_binding_t unbound = {.state = (uint8_t)XIAOTAI_UI_UNBOUND};
        (void)xiaotai_live_set_binding(&unbound);
        xiaotai_err_t rerr = xiaotai_restart_request(XIAOTAI_QUIESCE_BINDING, 0U);
        if (rerr != XIAOTAI_OK) {
            rerr = xiaotai_restart_request_direct(XIAOTAI_QUIESCE_BINDING);
        }
        if (rerr != XIAOTAI_OK) {
            XIAOTAI_LOGE(TAG, "factory reset restart request failed: err=%d", (int)rerr);
            xiaotai_identity_publish_restart_erase();
            coord_lock();
            if (s_factory_reset_gen == gen) {
                s_factory_reset_pending = false;
                s_factory_reset_phase = FR_PHASE_IDLE;
            }
            coord_unlock();
            xiaotai_live_notify_system_reset_failed();
            wake_worker();
        } else {
            XIAOTAI_LOGI(TAG, "factory reset committed: wifi & identity erased, orderly restart scheduled");
        }
    } else {
        XIAOTAI_LOGE(TAG, "factory reset identity erase failed: err=%d", (int)erase_err);
        xiaotai_live_notify_system_reset_failed();
        wake_worker();
    }

    if (release_hold) xiaotai_restart_release();
}

static void on_factory_reset_erased(xiaotai_err_t result, void *ctx)
{
    const uint32_t gen = (uint32_t)(uintptr_t)ctx;
    coord_lock();
    if (!s_factory_reset_pending || s_factory_reset_gen != gen ||
        s_factory_reset_phase != FR_PHASE_WAIT_IDENTITY) {
        coord_unlock();
        return;
    }
    s_factory_reset_erase_err = result;
    s_factory_reset_phase = FR_PHASE_WAIT_OWNER_FINISH;
    s_factory_reset_finish_pending = true;
    s_factory_reset_finish_retries = 0U;
    coord_unlock();

    if (xiaotai_run(owner_finish_factory_reset, ctx) == XIAOTAI_OK) {
        coord_lock();
        if (s_factory_reset_gen == gen) s_factory_reset_finish_pending = false;
        coord_unlock();
        return;
    }

    /* Owner queue momentarily full: let live_online_worker retry boundedly rather
     * than silently dropping UNBOUND publication or orderly restart. */
    wake_worker();
}

static void on_factory_reset_net_timeout(void *ctx)
{
    const uint32_t gen = (uint32_t)(uintptr_t)ctx;
    bool timed_out = false;
    coord_lock();
    if (s_factory_reset_pending && s_factory_reset_gen == gen && s_factory_reset_phase == FR_PHASE_WAIT_NET) {
        s_factory_reset_timer = 0U;
        timed_out = true;
    }
    coord_unlock();
    if (timed_out) {
        abort_factory_reset_owner(gen, "net_reprovision_timeout", XIAOTAI_ERR_TIMEOUT);
    }
}

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
/* Network erase and logout can finish in either order. Do not let identity
 * erasure overtake an open recognition request. Poll only on the owner. */
static void erase_when_idle(void *ctx)
{
    const uint32_t gen = (uint32_t)(uintptr_t)ctx;
    coord_lock();
    const bool valid = s_factory_reset_pending && s_factory_reset_gen == gen &&
                       s_factory_reset_phase == FR_PHASE_WAIT_IDENTITY;
    coord_unlock();
    if (!valid) return;
    xiaotai_err_t err;
    if (!live_local_sound_idle()) {
        uint32_t timer;
        err = xiaotai_timer_start(LIVE_START_FACTORY_RESET_OWNER_RETRY_MS, erase_when_idle, ctx, &timer);
    } else {
        err = xiaotai_identity_erase_for_restart(on_factory_reset_erased, ctx);
    }
    if (err) abort_factory_reset_owner(gen, "identity_erase_enqueue", err);
}
#endif

static void on_net_reprovision_done_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!event || event->args.value <= 0) return;
    const uint32_t req_gen = (uint32_t)event->args.value;
    xiaotai_err_t net_err = XIAOTAI_FAIL;
    if (event->data && event->size == sizeof(int32_t)) {
        int32_t code = (int32_t)XIAOTAI_FAIL;
        memcpy(&code, event->data, sizeof(code));
        net_err = (xiaotai_err_t)code;
    }

    uint32_t tid = 0U;
    bool matched = false;
    coord_lock();
    if (s_factory_reset_pending && s_factory_reset_gen == req_gen &&
        s_factory_reset_phase == FR_PHASE_WAIT_NET) {
        matched = true;
        tid = s_factory_reset_timer;
        s_factory_reset_timer = 0U;
        if (net_err == XIAOTAI_OK) {
            s_factory_reset_phase = FR_PHASE_WAIT_IDENTITY;
        }
    }
    coord_unlock();
    if (!matched) return;
    if (tid != 0U) xiaotai_timer_cancel(tid);

    if (net_err != XIAOTAI_OK) {
        /* Wi-Fi credential forget failed: NEVER proceed to erase identity! */
        abort_factory_reset_owner(req_gen, "net_reprovision", net_err);
        return;
    }

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    live_local_sound_pause();
    erase_when_idle((void *)(uintptr_t)req_gen);
#else
    const xiaotai_err_t ierr =
        xiaotai_identity_erase_for_restart(on_factory_reset_erased, (void *)(uintptr_t)req_gen);
    if (ierr != XIAOTAI_OK) {
        abort_factory_reset_owner(req_gen, "identity_erase_enqueue", ierr);
    }
#endif
}

static xiaotai_err_t live_factory_reset_bridge(void *ctx)
{
    (void)ctx;
    uint32_t timeout_ms = LIVE_START_FACTORY_RESET_NET_TIMEOUT_MS;
    coord_lock();
    if (s_factory_reset_pending) {
        coord_unlock();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    /* Acquire restart hold atomically before exposing s_factory_reset_hold so no
     * concurrent teardown can release before hold or leak a hold on abort. */
    xiaotai_restart_hold();
    ++s_factory_reset_gen;
    if (s_factory_reset_gen == 0U || s_factory_reset_gen > 0x7FFFFFFFU) s_factory_reset_gen = 1U;
    const uint32_t gen = s_factory_reset_gen;
    s_factory_reset_pending = true;
    s_factory_reset_hold = true;
    s_factory_reset_finish_pending = false;
    s_factory_reset_finish_retries = 0U;
    s_factory_reset_stop_retries = 0U;
    s_factory_reset_phase = FR_PHASE_WAIT_NET;
    s_factory_reset_timer = 0U;
    s_factory_reset_erase_err = XIAOTAI_OK;
    bind_retry_clear_locked();
    if (s_factory_reset_timeout_ms != 0U) timeout_ms = s_factory_reset_timeout_ms;
    coord_unlock();

    wake_worker();

    cancel_pending_bind();

    uint32_t tid = 0U;
    const xiaotai_err_t terr =
        xiaotai_timer_start(timeout_ms, on_factory_reset_net_timeout, (void *)(uintptr_t)gen, &tid);
    if (terr != XIAOTAI_OK) {
        abort_factory_reset_owner(gen, "net_timer", terr);
        return terr;
    }
    coord_lock();
    if (s_factory_reset_pending && s_factory_reset_gen == gen && s_factory_reset_phase == FR_PHASE_WAIT_NET) {
        s_factory_reset_timer = tid;
    } else {
        tid = 0U;
    }
    coord_unlock();

    const xiaotai_args_t args = {.value = (int32_t)gen};
    const xiaotai_err_t nerr = xiaotai_intent_post("net.live.reprovision", &args);
    if (nerr != XIAOTAI_OK) {
        abort_factory_reset_owner(gen, "net_reprovision_post", nerr);
        return nerr;
    }
    return XIAOTAI_OK;
}

static void live_bind_expiry_bridge(const xiaotai_cloud_service_expiry *expiry, uint8_t bind_reason, void *ctx)
{
    (void)ctx;
    (void)xiaotai_live_set_binding_expiry(expiry, bind_reason);
}

static void live_bind_state_bridge(const xiaotai_ui_binding_t *binding, void *ctx)
{
    (void)ctx;
    /* A zero-generation UNBOUND is the worker's invalidation, not a cancel. */
    if (!binding || !binding->generation) return;
    coord_lock();
    if (binding->generation <= s_rebind_after_bind_gen) {
        coord_unlock();
        return;
    }
    if (binding->generation > s_bind_gen) s_bind_gen = binding->generation;
    coord_unlock();
    (void)xiaotai_live_set_binding(binding);
    if (binding->state == XIAOTAI_UI_BOUND) {
        coord_lock();
        /* A login can arm rebind during the UI handoff above. */
        if (binding->generation <= s_rebind_after_bind_gen) {
            coord_unlock();
            return;
        }
        s_rebind_gen = 0U;
        s_bind_started = false;
        s_online_next_retry_us = 0;
        s_online_retry_net_gen = 0U;
        coord_unlock();
        wake_worker();
    } else if (binding->state == XIAOTAI_UI_BIND_WAITING) {
        coord_lock();
        if (binding->code[0] != '\0' && s_bind_code_us == 0) s_bind_code_us = xiaotai_time_us();
        /* The user may have started this one by hand after a cancel. */
        s_bind_started = true;
        s_bind_cancelled = false;
        coord_unlock();
    } else if (binding->state == XIAOTAI_UI_BIND_FAILED) {
        coord_lock();
        /* The same state can be delivered twice; one attempt schedules once. */
        const bool fresh = s_bind_failed_gen != binding->generation;
        s_bind_failed_gen = binding->generation;
        coord_unlock();
        if (fresh) bind_retry_schedule();
    } else if (binding->state == XIAOTAI_UI_UNBOUND) {
        /* A retry scheduled before a manual one must not undo the user's cancel.
         * A factory reset cancels too; if it fails, binding goes on. */
        coord_lock();
        bind_retry_clear_locked();
        s_bind_started = false;
        s_bind_cancelled = !s_factory_reset_pending;
        coord_unlock();
    }
}

static xiaotai_err_t live_start_cleanup_session(void)
{
#ifdef XIAOTAI_LIVE_OTA_BUILD
    live_ota_stop();
#endif
    stop_online_worker();
    xiaotai_live_binding_reset();
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    live_local_sound_pause();
#endif
    /* No worker may retain a borrowed session during destruction. */
    if (xiaotai_live_binding_wait_workers_idle(LIVE_START_BIND_BUDGET_MS) != XIAOTAI_OK ||
        xiaotai_live_wait_workers_idle(LIVE_START_HTTP_TIMEOUT_MS + LIVE_START_CLEANUP_MARGIN_MS) != XIAOTAI_OK)
        return XIAOTAI_ERR_BUSY;
    xiaotai_live_set_system_hooks(NULL);
    xiaotai_live_set_bind_hooks(NULL);
    xiaotai_live_set_cloud(NULL, NULL);
    xiaotai_live_set_media(NULL);
    for (unsigned tries = 0U; tries < 50U; ++tries) {
        session_lock();
        if (s_cloud_session == NULL) {
            session_unlock();
            break;
        }
        if (s_online_stop_pending) {
            if (xiaotai_cloud_service_online_stop(s_cloud_session) == XIAOTAI_OK) {
                s_online_stop_pending = false;
            }
        }
        const xiaotai_err_t derr = xiaotai_cloud_service_session_destroy(&s_cloud_session);
        if (derr == XIAOTAI_OK) {
            s_online_stop_pending = false;
            session_unlock();
            break;
        }
        session_unlock();
        (void)xiaotai_signal_take(&s_worker_sig, 10U);
    }
    session_lock();
    const bool still_busy = (s_cloud_session != NULL);
    session_unlock();
    if (still_busy) {
        XIAOTAI_LOGW(TAG, "cloud session still busy during cleanup; handle retained");
        return XIAOTAI_ERR_BUSY;
    }
    s_online_stop_pending = false;
    return XIAOTAI_OK;
}

static xiaotai_err_t live_setting_changed(xiaotai_ui_setting_key_t key, uint16_t value, void *ctx)
{
    (void)ctx;
    const char *name = live_preference_key(key);
    if (!name) return XIAOTAI_OK;
    const xiaotai_err_t err = xiaotai_preferences_store_int(
        name, key == XIAOTAI_UI_SETTING_SPEAKER_ENABLED ? !value : value);
    if (err) XIAOTAI_LOGW(TAG, "preference queue failed: key=%s err=%d", name, (int)err);
    return err;
}

static xiaotai_err_t live_module_init(void)
{
    ensure_sync();
    const xiaotai_err_t clean_err = live_start_cleanup_session();
    if (clean_err != XIAOTAI_OK) {
        XIAOTAI_LOGE(TAG, "previous cloud session still busy: %d", (int)clean_err);
        return clean_err;
    }

    if (s_url[0] != '\0') {
        xiaotai_cloud_service_session_options opts = {
            .http_ms = LIVE_START_HTTP_TIMEOUT_MS,
            .bind_budget_ms = LIVE_START_BIND_BUDGET_MS,
            .cleanup_margin_ms = LIVE_START_CLEANUP_MARGIN_MS,
        };
        const size_t url_len = strnlen(s_url, sizeof(opts.builtin_url));
        if (url_len >= sizeof(opts.builtin_url)) {
            XIAOTAI_LOGE(TAG, "discovery url exceeds cloud session capacity");
            return XIAOTAI_ERR_INVALID_SIZE;
        }
        memcpy(opts.builtin_url, s_url, url_len + 1U);
        xiaotai_cloud_service_session *created = NULL;
        const xiaotai_err_t serr = xiaotai_cloud_service_session_create(&opts, &created);
        if (serr != XIAOTAI_OK) {
            XIAOTAI_LOGE(TAG, "cloud session create failed: %d", (int)serr);
            return serr;
        }
        session_lock();
        s_cloud_session = created;
        session_unlock();
    }

    xiaotai_live_media_ops_t media_ops = xiaotai_live_media_ops_production();
    media_ops.set_inputs = xiaotai_media_set_inputs;
    media_ops.get_video_capabilities = live_video_capabilities;
    media_ops.prompt_start = xiaotai_media_prompt_start;
    media_ops.prompt_cancel = xiaotai_media_prompt_cancel;
    media_ops.mix_start = xiaotai_media_mix_start;
    media_ops.mix_cancel = xiaotai_media_mix_cancel;
    const xiaotai_live_cloud_ops_t cloud_ops = xiaotai_live_cloud_ops_production();
    const xiaotai_live_bind_hooks_t bind_hooks = {
        .on_action = live_bind_action_bridge,
        .ctx = NULL,
    };
    xiaotai_live_system_hooks_t system_hooks = {
        .reprovision = live_reprovision_bridge,
        .factory_reset = live_factory_reset_bridge,
        .contacts_refresh = live_contacts_refresh_bridge,
        .on_setting_changed = live_setting_changed,
        .ctx = NULL,
    };
    xiaotai_live_set_media(&media_ops);
    if (s_has_available_needs) {
        live_set_view_playback_capable((s_available_needs & XIAOTAI_NEED_AUDIO_OUT) != 0U);
    }
    xiaotai_live_set_cloud(s_cloud_session, &cloud_ops);
    xiaotai_live_set_bind_hooks(&bind_hooks);
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    live_station_install(&system_hooks);
#endif
    xiaotai_live_set_system_hooks(&system_hooks);

    const xiaotai_live_config_t cfg = {
        .version = XIAOTAI_LIVE_CONFIG_VERSION,
        .size = sizeof(cfg),
        .ring_timeout_ms = LIVE_START_RING_TIMEOUT_MS,
        .answer_timeout_ms = LIVE_START_ANSWER_TIMEOUT_MS,
    };
    xiaotai_err_t err = xiaotai_live_register(&cfg);
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    if (!err) err = live_station_subscribe();
    if (!err) err = live_observation_init();
#endif
    if (!err && s_has_available_needs) err = live_restore_settings(s_available_needs, xiaotai_preferences_load_int);
    if (!err) err = xiaotai_event_subscribe("net.state", on_link_event, NULL);
    if (!err) err = xiaotai_event_subscribe("net.signal", on_link_event, NULL);
    if (err == XIAOTAI_OK) err = xiaotai_event_subscribe("net.up", on_net_up_event, NULL);
    if (err == XIAOTAI_OK) err = xiaotai_event_subscribe("net.live.mac", on_net_mac_event, NULL);
    if (err == XIAOTAI_OK) err = xiaotai_event_subscribe("net.down", on_net_down_event, NULL);
    if (err == XIAOTAI_OK) err = xiaotai_event_subscribe("net.provision", on_net_provision_event, NULL);
    if (err == XIAOTAI_OK) {
        err = xiaotai_event_subscribe("net.live.reprovision.done", on_net_reprovision_done_event, NULL);
    }
    if (err == XIAOTAI_OK) err = xiaotai_event_subscribe("presence.changed", on_presence_changed_event, NULL);
    if (!err) err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_CONTACTS_UPDATED, on_contacts_updated, NULL);
    if (err == XIAOTAI_OK) err = xiaotai_event_subscribe("presence.heartbeat", on_presence_heartbeat_event, NULL);
    if (err == XIAOTAI_OK) {
        err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_CALL_SIGNAL, on_call_signal_event, NULL);
    }
    if (!err) err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_VOIP_SIGNAL, on_call_signal_event,
                                             (void *)(uintptr_t)VOIP_SIGNAL);
    if (!err) err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_ROOM_SIGNAL, on_call_signal_event,
                                             (void *)(uintptr_t)ROOM_SIGNAL);
    if (err == XIAOTAI_OK) {
        err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC, on_rtc_event, NULL);
    }
    if (err == XIAOTAI_OK) {
        err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_COMMAND, on_rtc_command_event, NULL);
    }
    if (err == XIAOTAI_OK) {
        err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_KEY, on_rtc_key_event, NULL);
    }
    if (err != XIAOTAI_OK) {
        XIAOTAI_LOGE(TAG, "live module init failed: %d", (int)err);
        live_start_cleanup_session();
        return err;
    }

    xiaotai_ui_binding_t initial_bind = {0};
    const xiaotai_identity_state_t identity = xiaotai_identity_state();
    if (identity == XIAOTAI_IDENTITY_VALID) atomic_store(&s_boot_health, BOOT_BOUND);
    else if (identity == XIAOTAI_IDENTITY_ABSENT || identity == XIAOTAI_IDENTITY_INCOMPLETE)
        atomic_store(&s_boot_health, BOOT_UNBOUND);
    if (identity == XIAOTAI_IDENTITY_VALID) {
        initial_bind.state = (uint8_t)XIAOTAI_UI_BOUND;
        char dev_id[XIAOTAI_IDENTITY_DEVICE_ID_MAX + 1U] = {0};
        if (xiaotai_identity_device_id(dev_id, sizeof(dev_id)) == XIAOTAI_OK) {
            (void)xiaotai_live_set_device_id(dev_id);
        }
    } else {
        initial_bind.state = (uint8_t)XIAOTAI_UI_UNBOUND;
    }
    (void)xiaotai_live_set_binding(&initial_bind);
    return XIAOTAI_OK;
}

static void live_module_start(void)
{
    s_link_timer = 0;
    s_last_cloud = (xiaotai_cloud_service_online_stats){0};
    refresh_views(NULL);
    const xiaotai_err_t snapshot = xiaotai_live_refresh_net_snapshot();
    if (!s_cloud_session || !atomic_load(&s_sync_ready)) return;

    coord_lock();
    if (s_worker_running) {
        coord_unlock();
        return;
    }
    s_worker_stop = false;
    s_worker_running = true;
    net_refresh_locked(snapshot == XIAOTAI_ERR_BUSY);
    coord_unlock();
    while (xiaotai_signal_take(&s_worker_done, 0U)) {}

    xiaotai_task_t task;
    const xiaotai_task_config_t cfg = {
        .name = "live_online",
        .entry = live_online_worker,
        .arg = s_cloud_session,
        .stack_bytes = xiaotai_mem_has_external() ? LIVE_START_WORKER_STACK_BYTES_EXTERNAL
                                                  : LIVE_START_WORKER_STACK_BYTES,
        .stack = XIAOTAI_MEM_BULK,
        .priority = LIVE_START_WORKER_PRIORITY,
        .core = XIAOTAI_CORE_ANY,
    };
    const xiaotai_err_t err = xiaotai_task_create(&cfg, &task);
    if (err != XIAOTAI_OK) {
        coord_lock();
        s_worker_running = false;
        coord_unlock();
        XIAOTAI_LOGE(TAG, "live online worker create failed: %d", (int)err);
        return;
    }
#ifdef XIAOTAI_LIVE_OTA_BUILD
    const uint32_t panel = XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_TOUCH;
    if ((s_available_needs & panel) != panel || !XIAOTAI_LIVE_OTA_BUILD) return;
    xiaotai_firmware_t fw = {0};
    xiaotai_firmware(&fw);
    xiaotai_cloud_ota_query_fields local = {
        .firmware_family = "xiaotai", .build_number = XIAOTAI_LIVE_OTA_BUILD
    };
    if (!fw.chip || !fw.chip[0] || strlen(fw.chip) >= sizeof local.chip_model ||
        !fw.version || strlen(fw.version) >= sizeof local.firmware_version ||
        sizeof(XIAOTAI_PROFILE_MODEL) > sizeof local.board_model) return;
    copy_bounded(local.chip_model, sizeof local.chip_model, fw.chip);
    copy_bounded(local.board_model, sizeof local.board_model, XIAOTAI_PROFILE_MODEL);
    copy_bounded(local.firmware_version, sizeof local.firmware_version, fw.version);
    live_ota_start(s_cloud_session, xiaotai_hal_ota_writer(), xiaotai_hal_ota_observer(), &local);
#endif
}

/* Binding has its own request IDs. Only the owner maps its single active
 * request to the same monotonically increasing media IDs as call tones. */
static uint64_t s_voice_request, s_voice_prompt;

static bool live_voice_start(uint64_t request, bool headless)
{
    const uint64_t prompt = live_next_prompt_generation();
    if (!bind_voice_start(prompt, headless)) return false;
    s_voice_request = request;
    s_voice_prompt = prompt;
    return true;
}

static void live_voice_stop(uint64_t request)
{
    if (!s_voice_prompt || request != s_voice_request) return;
    bind_voice_stop(s_voice_prompt);
    s_voice_prompt = s_voice_request = 0;
}

xiaotai_err_t xiaotai_live_start_bind_fingerprint(const uint8_t mac[XIAOTAI_IDENTITY_MAC_BYTES])
{
    if (!mac) return XIAOTAI_ERR_INVALID_ARG;
    if (!s_cloud_session) return XIAOTAI_ERR_INVALID_STATE;

    char fingerprint[XIAOTAI_IDENTITY_FINGERPRINT_MAX + 1U];
    const xiaotai_err_t fperr = xiaotai_identity_fingerprint(mac, fingerprint, sizeof(fingerprint));
    if (fperr != XIAOTAI_OK) return fperr;

    coord_lock();
    const bool require_local_confirm = s_bind_require_local_confirm;
    coord_unlock();

    xiaotai_live_binding_env_t env = xiaotai_live_binding_env_production(
        s_cloud_session,
        fingerprint,
        LIVE_START_HTTP_TIMEOUT_MS,
        LIVE_START_BIND_BUDGET_MS,
        first_identity_read,
        first_identity_install,
        first_identity_hold,
        first_identity_release,
        live_bind_state_bridge,
        NULL);
    env.rebind_generation = rebind_pending;
    env.identity_generation = xiaotai_identity_generation;
    env.replace = first_identity_replace;
    env.recover = first_identity_recover;
    env.require_local_confirm = require_local_confirm;
    env.on_expiry = live_bind_expiry_bridge;
    env.bind_fetch_tts = xiaotai_cloud_service_bind_fetch_tts;
    env.headless = s_has_available_needs && !(s_available_needs & XIAOTAI_NEED_DISPLAY);
    env.voice_load = bind_voice_load;
    env.voice_start = live_voice_start;
    env.voice_stop = live_voice_stop;
    return xiaotai_live_binding_configure(&env);
}

void xiaotai_live_start_set_bind_local_confirm(bool require_local_confirm)
{
    coord_lock();
    s_bind_require_local_confirm = require_local_confirm;
    coord_unlock();
}

xiaotai_err_t xiaotai_live_start_last_error(void) { return s_last_err; }

xiaotai_err_t xiaotai_live_start_online_stats(xiaotai_cloud_service_online_stats *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = (xiaotai_cloud_service_online_stats){0};
    if (!atomic_load(&s_sync_ready)) return XIAOTAI_ERR_INVALID_STATE;
    session_lock();
    const xiaotai_err_t err =
        s_cloud_session ? xiaotai_cloud_service_online_snapshot(s_cloud_session, out) : XIAOTAI_ERR_INVALID_STATE;
    session_unlock();
    return err;
}

void xiaotai_live_start_set_contacts_retry_base_ms(uint32_t base_ms)
{
    coord_lock();
    s_contacts_retry_base_ms = base_ms;
    coord_unlock();
}

void xiaotai_live_start_set_factory_reset_timeout_ms(uint32_t timeout_ms)
{
    coord_lock();
    s_factory_reset_timeout_ms = timeout_ms;
    coord_unlock();
}

static bool module_conflicts(const xiaotai_module_t *module,
                             const xiaotai_module_t *const *modules, size_t count)
{
    const char *name = module->name;
    if (!name || !*name || !strcmp(name, "identity") || !strcmp(name, "live")) return true;
    for (size_t i = 0; i < count; ++i) {
        if (module == modules[i] || !strcmp(name, modules[i]->name)) return true;
    }
    return false;
}

xiaotai_err_t xiaotai_live_options_install(const xiaotai_live_options_t *options)
{
    if (s_start_called || s_options.ui_app || xiaotai_framework_active()) {
        return XIAOTAI_ERR_INVALID_STATE;
    }
    xiaotai_live_options_t resolved;
    const xiaotai_err_t err = xiaotai_live_options_resolve(options, &resolved);
    if (err != XIAOTAI_OK) return err;
    if (resolved.module_count > XIAOTAI_FRAMEWORK_MAX_MODULES - LIVE_BUILTIN_COUNT) {
        return XIAOTAI_ERR_INVALID_SIZE;
    }
    /* Reserve the default network name and check the actual provider at startup. */
    for (size_t i = 0; i < resolved.module_count; ++i) {
        const xiaotai_module_t *module = resolved.modules[i];
        if (!strcmp(module->name, "net") || module_conflicts(module, resolved.modules, i)) {
            return XIAOTAI_ERR_INVALID_ARG;
        }
    }
    s_options = resolved;
    return XIAOTAI_OK;
}

/* Only after the framework has released its borrowed tables. Modules have
 * no stop callback. Drop the assembly references in reverse append order. */
static void release_assembly(void)
{
    for (size_t i = 2; i > 0; --i) s_applications[i - 1] = NULL;
    s_console_app = (xiaotai_application_t){0};
    s_ui_app = (xiaotai_application_t){0};
    for (size_t i = LIVE_BUILTIN_COUNT + s_options.module_count; i > 0; --i) {
        s_modules[i - 1] = NULL;
    }
    s_live_mod = (xiaotai_module_t){0};
    s_net_mod = (xiaotai_module_t){0};
    s_identity_mod = (xiaotai_module_t){0};
    s_options = (xiaotai_live_options_t){0};
    if (s_video_bound) {
        (void)xiaotai_live_video_ui_install(NULL);
        s_video_bound = false;
    }
}

/* For a complete reset call xiaotai_framework_reset() first. While the
 * framework is active its borrowed tables and startup selection stay live. */
void xiaotai_live_start_reset(void)
{
#ifdef XIAOTAI_LIVE_OTA_BUILD
    live_ota_stop();
#endif
    stop_online_worker();
    atomic_store(&s_boot_health, 0U);
    xiaotai_live_reset();
    (void)live_start_cleanup_session();
    /* Finalize settings after the last session writer has stopped. */
    if (!xiaotai_framework_active()) {
        (void)xiaotai_preferences_flush(3000);
        xiaotai_preferences_reset();
    }
    coord_lock();
    s_contacts_retry_base_ms = 0U;
    s_factory_reset_timeout_ms = 0U;
    s_bind_require_local_confirm = (XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM != 0);
    coord_unlock();
    memset(s_url, 0, sizeof(s_url));
    if (!xiaotai_framework_active()) {
        release_assembly();
        s_start_called = false;
    }
    s_last_err = XIAOTAI_OK;
    s_available_needs = 0U;
    s_has_available_needs = false;
}

static bool startup_failed(const char *step, xiaotai_err_t err)
{
    if (err == XIAOTAI_OK) return false;
    s_last_err = err;
    XIAOTAI_LOGE(TAG, "%s failed: %d", step, (int)err);
    return true;
}

static void start_application(const char *url, void (*boot)(void))
{
    s_last_err = XIAOTAI_OK;
    xiaotai_at_set_board(&s_live_at_board);

    /* Step 1: Run optional board boot hook once before HAL initialization. */
    if (boot) boot();

    /* Step 2: Prepare board HAL capabilities and handle-less display/input callbacks. */
    uint32_t available_needs = 0U;
    xiaotai_live_display_t display = {0};
    xiaotai_err_t err = xiaotai_hal_live_prepare(&available_needs, &display);
    if (startup_failed("hal live prepare", err)) return;
    s_available_needs = available_needs;
    s_has_available_needs = true;

    /* Step 3: Acquire generation-scoped L4a media frame pump callbacks. */
    xiaotai_live_pump_t pump = {0};
    err = xiaotai_net_live_pump_get(&pump);
    if (startup_failed("net live pump get", err)) return;

    /* Step 4: Install display/input value callbacks into L1 status_panel. */
    err = xiaotai_live_ui_install(&display);
    if (startup_failed("live ui install", err)) return;

    /* Step 4b: Wire borrowed live video frame source from L4b into L1 UI before framework start. */
    xiaotai_live_video_source_t video_source = {0};
    err = xiaotai_media_live_video_source_get(&video_source);
    const bool has_video = err == XIAOTAI_OK;
    if (err != XIAOTAI_ERR_NOT_SUPPORTED && startup_failed("media live video source get", err)) return;
    err = xiaotai_live_video_ui_install(has_video ? &video_source : NULL);
    if (startup_failed("live video ui install", err)) return;
    s_video_bound = has_video;

#if defined(XIAOTAI_LIVE_SURFACE_IO) && XIAOTAI_LIVE_SURFACE_IO
    if (startup_failed("xt_live_install_surface", xt_live_install_surface())) return;
#endif

    /* Step 5: Install L4a network snapshot and media pump callbacks into L2 business. */
    err = xiaotai_live_business_install(xiaotai_net_live_snapshot, &pump);
    if (startup_failed("live business install", err)) return;

    /* Step 6: Assemble static module/application descriptors and start framework. */
    xiaotai_module_t net_mod = {0};
    err = xiaotai_net_live_module(url, &net_mod);
    if (err == XIAOTAI_OK && module_conflicts(&net_mod, s_options.modules, s_options.module_count)) {
        err = XIAOTAI_ERR_INVALID_ARG;
    }
    if (startup_failed("net live module", err)) return;

    xiaotai_application_t ui_app = {0};
    err = s_options.ui_app(&ui_app);
    if (err == XIAOTAI_OK && (!ui_app.name || !ui_app.name[0])) err = XIAOTAI_ERR_INVALID_ARG;
    if (startup_failed("live ui app", err)) return;

    xiaotai_application_t console_app = {0};
    err = xiaotai_live_console_app(&console_app);
    if (err == XIAOTAI_OK && (!console_app.name || !*console_app.name ||
                              !strcmp(ui_app.name, console_app.name))) {
        err = XIAOTAI_ERR_INVALID_ARG;
    }
    if (startup_failed("live console app", err)) return;

    memset(s_url, 0, sizeof(s_url));
    if (url != NULL && url[0] != '\0') {
        const size_t url_len = strnlen(url, sizeof(s_url));
        if (url_len >= sizeof(s_url)) {
            s_last_err = XIAOTAI_ERR_INVALID_SIZE;
            XIAOTAI_LOGE(TAG, "discovery url too long");
            return;
        }
        memcpy(s_url, url, url_len + 1U);
    }

#ifdef XIAOTAI_LIVE_LEGACY_IDENTITY_SPACE
    /* This board's firmware before 3.0 kept the binding as one record. Keep that
     * record in use, with the fingerprint and client id the device was bound with;
     * one that cannot be read is never treated as unbound, so nothing overwrites it. */
    static const xiaotai_identity_config_t k_legacy_identity = {
        .layout = XIAOTAI_IDENTITY_LAYOUT_RECORD,
        .space = XIAOTAI_LIVE_LEGACY_IDENTITY_SPACE,
        .fingerprint = XIAOTAI_LIVE_LEGACY_FINGERPRINT,
        .client_prefix = XIAOTAI_LIVE_LEGACY_CLIENT_PREFIX,
        .storage_error_unbound = false,
    };
    err = xiaotai_identity_configure(&k_legacy_identity);
    if (startup_failed("identity configure", err)) return;
#endif

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    if (startup_failed("live_choices_configure", live_choices_configure())) return;
#endif
    s_identity_mod = (xiaotai_module_t){
        .name = "identity",
        .init = xiaotai_engine_identity_init,
    };
    s_net_mod = net_mod;
    static const xiaotai_priority_t k_live_priorities[] = {
        {"call", 10}, {"ai", 5}, {"room", 4}, {"view", 3}, {NULL, 0},
    };
    s_live_mod = (xiaotai_module_t){
        .name = "live",
        .init = live_module_init,
        .start = live_module_start,
        .activities = k_live_priorities,
    };
    s_modules[0] = &s_identity_mod;
    s_modules[1] = &s_net_mod;
    s_modules[2] = &s_live_mod;
    for (size_t i = 0; i < s_options.module_count; ++i) {
        s_modules[LIVE_BUILTIN_COUNT + i] = s_options.modules[i];
    }

    s_ui_app = ui_app;
    s_console_app = console_app;
    s_applications[0] = &s_ui_app;
    s_applications[1] = &s_console_app;

    const xiaotai_framework_config_t fw_cfg = {
        .modules = s_modules,
        .module_count = LIVE_BUILTIN_COUNT + s_options.module_count,
        .applications = s_applications,
        .application_count = sizeof(s_applications) / sizeof(s_applications[0]),
        .available_needs = available_needs,
        .reserve_owner_terminal = true,
    };
    err = xiaotai_framework_start(&fw_cfg);
    if (startup_failed("framework start", err)) {
        live_start_cleanup_session();
        memset(s_url, 0, sizeof(s_url));
        return;
    }
}

void xiaotai_app_start(const char *url, void (*boot)(void))
{
    if (xiaotai_framework_active()) {
        s_last_err = XIAOTAI_ERR_INVALID_STATE;
        XIAOTAI_LOGE(TAG, "cannot start: framework already active");
        return;
    }
    atomic_store(&s_boot_health, 0U);
    s_start_called = true;
    if (!s_options.ui_app) (void)xiaotai_live_options_resolve(NULL, &s_options);
    start_application(url, boot);
    if (s_last_err != XIAOTAI_OK && !xiaotai_framework_active()) release_assembly();
    atomic_fetch_or(&s_boot_health, s_last_err == XIAOTAI_OK ? BOOT_STARTED : BOOT_FAILED);
}

#ifndef XIAOTAI_CUSTOM_LIVE_ENTRY
void xiaotai_esp_app_start(const char *url, void (*boot)(void)) {
    xiaotai_app_start(url, boot);
}
#endif
