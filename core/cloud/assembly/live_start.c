// SPDX-License-Identifier: MIT
/* L2 live assembly. The framework owner publishes cached views and routes
 * events. The online worker serializes binding, login, profile and contacts.
 * Stop and join it before destroying the session. Keep startup separate from
 * the bare-metal core/cloud/src probe and the desk business library. */
#include "live_start.h"
#if defined(XIAOTAI_LIVE_SURFACE_IO) && XIAOTAI_LIVE_SURFACE_IO
#include "live_surface_io.h"
#endif

#include "xiaotai/live_provider.h"
#include "online_runtime.h"
#include "xiaotai/identity_provider.h"
#include "live_binding_prompt.h"
#include "xiaotai/app_start.h"
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
#include "live_station.h"
#include "local.h"
#endif
#include "xiaotai/at.h"
#include "xiaotai/preferences.h"
#include "xiaotai/live_assembly.h"
#include "xiaotai/live_business.h"
#include "xiaotai/net_link.h"

static xiaotai_err_t s_last_err = XIAOTAI_OK;
atomic_bool cloud_sync_ready;
atomic_uint cloud_boot_health;

xiaotai_app_ota_health_t xiaotai_app_ota_health(void)
{
    const unsigned flags = atomic_load(&cloud_boot_health);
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

static xiaotai_mutex_t s_coord_lock;
static xiaotai_mutex_t s_session_lock;
static xiaotai_cloud_service_online_stats s_last_cloud; /* owner only, retained across busy reads */
static uint32_t s_available_needs;
static bool s_has_available_needs;

static void ensure_sync(void)
{
    if (!atomic_load(&cloud_sync_ready)) {
        if (xiaotai_mutex_init(&s_coord_lock) == XIAOTAI_OK &&
            xiaotai_mutex_init(&s_session_lock) == XIAOTAI_OK &&
            xiaotai_signal_init(&cloud_worker.sig) == XIAOTAI_OK &&
            xiaotai_signal_init(&cloud_worker.done) == XIAOTAI_OK) {
            atomic_store(&cloud_sync_ready, true);
        }
    }
}

void cloud_coord_lock(void)
{
    ensure_sync();
    (void)xiaotai_mutex_lock(&s_coord_lock, XIAOTAI_WAIT_FOREVER);
}

void cloud_coord_unlock(void) { xiaotai_mutex_unlock(&s_coord_lock); }

/* Dedicated leaf lock guarding s_cloud_session lifetime against concurrent
 * xiaotai_live_start_online_stats() reads and teardown. Never nested with
 * s_coord_lock. Owner diagnostics may only try the lock without waiting. */
static void session_lock(void)
{
    ensure_sync();
    (void)xiaotai_mutex_lock(&s_session_lock, XIAOTAI_WAIT_FOREVER);
}

static void session_unlock(void) { xiaotai_mutex_unlock(&s_session_lock); }

void cloud_wake_worker(void)
{
    if (atomic_load(&cloud_sync_ready)) {
        xiaotai_signal_give(&cloud_worker.sig);
    }
}

void cloud_copy_bounded(char *dst, size_t cap, const char *src)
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
void cloud_refresh_diagnostics(void)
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
    cloud_copy_bounded(diag.firmware_version, sizeof diag.firmware_version, fw.version);
    xiaotai_mem_stats_t stats = {0};
    xiaotai_mem_stats(XIAOTAI_MEM_INTERNAL, &stats);
    diag.internal_free_bytes = sat_u32(stats.free);
    diag.internal_min_free_bytes = sat_u32(stats.minimum_free);
    if (diag.has_external_mem) {
        xiaotai_mem_stats(XIAOTAI_MEM_BULK, &stats);
        diag.bulk_free_bytes = sat_u32(stats.free);
    }
    if (atomic_load(&cloud_sync_ready) && xiaotai_mutex_lock(&s_session_lock, 0U)) {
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

void cloud_refresh_views(void *ctx)
{
    (void)ctx;
    xiaotai_timer_cancel(s_link_timer);
    refresh_link(NULL);
    cloud_refresh_diagnostics();
}

static void on_link_event(const xiaotai_event_t *event, void *ctx)
{
    (void)event;
    cloud_refresh_views(ctx);
}

void cloud_publish_online(bool online, uint64_t generation)
{
    (void)xiaotai_live_set_online(online, generation);
    if (xiaotai_on_owner()) cloud_refresh_views(NULL);
    else (void)xiaotai_run(cloud_refresh_views, NULL);
}

/* The media query describes board hardware, not which display started.
 * Keep camera uplink when the prepared assembly has no display sink. */
xiaotai_media_status_t cloud_live_video_capabilities(xiaotai_media_video_capabilities_t *out)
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

static void deliver_signal(const pending_signal_t *sig)
{
    switch (sig->kind) {
    case VOIP_SIGNAL: live_voip_signal(&sig->voip); break;
    case ROOM_SIGNAL: live_room_signal(&sig->room); break;
    case DEVICE_SIGNAL: (void)xiaotai_live_feed_call_signal(&sig->device); break;
    }
}

static bool version_text_valid(const char *v)
{
    return v != NULL && v[0] >= '0' && v[0] <= '9';
}

static void build_profile_fields(xiaotai_cloud_service_profile_fields *out)
{
    memset(out, 0, sizeof(*out));
    cloud_coord_lock();
    const xiaotai_media_video_capabilities_t caps = cloud_link.video;
    cloud_coord_unlock();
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
    cloud_copy_bounded(out->version, sizeof(out->version), version_text_valid(fw.version) ? fw.version : "3.0.0-dev");
#ifdef XIAOTAI_LIVE_OTA_BUILD
    /* Use the same build as the OTA query, not the three-part version default. */
    if (version_text_valid(fw.version)) out->build_number = XIAOTAI_LIVE_OTA_BUILD;
#endif
    cloud_copy_bounded(out->chip, sizeof(out->chip), (fw.chip && fw.chip[0]) ? fw.chip : "generic");
    cloud_copy_bounded(out->board, sizeof(out->board), XIAOTAI_PROFILE_MODEL);
    cloud_copy_bounded(out->family, sizeof(out->family), "xiaotai");
}

static void cloud_on_rtc_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!event || !event->data || event->size != sizeof(xiaotai_cloud_service_rtc_event)) return;
    xiaotai_cloud_service_rtc_event ev;
    memcpy(&ev, event->data, sizeof(ev));
    (void)xiaotai_live_feed_rtc_event(&ev);
}

static void cloud_on_rtc_command_event(const xiaotai_event_t *event, void *ctx)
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

static void cloud_on_rtc_key_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!event || !event->data || event->size != sizeof(xiaotai_cloud_service_rtc_key_event)) return;
    xiaotai_cloud_service_rtc_key_event ev;
    memcpy(&ev, event->data, sizeof(ev));
    if (ev.generation == 0U) return;
    (void)xiaotai_media_request_key(ev.generation);
}

const cloud_business_t cloud_business = {
    .deliver = deliver_signal,
    .profile = build_profile_fields,
    .refresh_network = xiaotai_live_refresh_net_snapshot,
    .video_caps = live_set_video_caps,
    .clock_ready = xiaotai_live_set_wall_clock,
    .resident = xiaotai_live_set_resident,
    .device_id = xiaotai_live_set_device_id,
    .binding = xiaotai_live_set_binding,
    .expiry = xiaotai_live_set_binding_expiry,
    .reset_failed = xiaotai_live_notify_system_reset_failed,
    .online = xiaotai_live_cloud_online,
    .wipe = xiaotai_live_wipe,
    .begin_contacts = live_contacts_begin,
    .cancel_contacts = live_contacts_cancel,
    .commit_contacts = live_contacts_commit,
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    .pause = live_local_sound_pause,
    .resume = live_local_sound_resume,
    .idle = live_local_sound_idle,
#endif
};

static xiaotai_err_t live_start_cleanup_session(void)
{
#ifdef XIAOTAI_LIVE_OTA_BUILD
    live_ota_stop();
#endif
    cloud_stop_online_worker();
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
        if (cloud_link.stop_pending) {
            if (xiaotai_cloud_service_online_stop(s_cloud_session) == XIAOTAI_OK) {
                cloud_link.stop_pending = false;
            }
        }
        const xiaotai_err_t derr = xiaotai_cloud_service_session_destroy(&s_cloud_session);
        if (derr == XIAOTAI_OK) {
            cloud_link.stop_pending = false;
            session_unlock();
            break;
        }
        session_unlock();
        (void)xiaotai_signal_take(&cloud_worker.sig, 10U);
    }
    session_lock();
    const bool still_busy = (s_cloud_session != NULL);
    session_unlock();
    if (still_busy) {
        XIAOTAI_LOGW(TAG, "cloud session still busy during cleanup; handle retained");
        return XIAOTAI_ERR_BUSY;
    }
    cloud_link.stop_pending = false;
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
    media_ops.get_video_capabilities = cloud_live_video_capabilities;
    media_ops.prompt_start = xiaotai_media_prompt_start;
    media_ops.prompt_cancel = xiaotai_media_prompt_cancel;
    media_ops.mix_start = xiaotai_media_mix_start;
    media_ops.mix_cancel = xiaotai_media_mix_cancel;
    const xiaotai_live_cloud_ops_t cloud_ops = xiaotai_live_cloud_ops_production();
    const xiaotai_live_bind_hooks_t bind_hooks = {
        .on_action = cloud_live_bind_action_bridge,
        .ctx = NULL,
    };
    xiaotai_live_system_hooks_t system_hooks = {
        .reprovision = cloud_live_reprovision_bridge,
        .factory_reset = cloud_live_factory_reset_bridge,
        .contacts_refresh = cloud_live_contacts_refresh_bridge,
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
    if (err == XIAOTAI_OK) err = xiaotai_event_subscribe("net.up", cloud_on_net_up_event, NULL);
    if (err == XIAOTAI_OK) err = xiaotai_event_subscribe("net.live.mac", cloud_on_net_mac_event, NULL);
    if (err == XIAOTAI_OK) err = xiaotai_event_subscribe("net.down", cloud_on_net_down_event, NULL);
    if (err == XIAOTAI_OK) err = xiaotai_event_subscribe("net.provision", cloud_on_net_provision_event, NULL);
    if (err == XIAOTAI_OK) {
        err = xiaotai_event_subscribe("net.live.reprovision.done", cloud_on_net_reprovision_done_event, NULL);
    }
    if (err == XIAOTAI_OK) err = xiaotai_event_subscribe("presence.changed", cloud_on_presence_changed_event, NULL);
    if (!err) err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_CONTACTS_UPDATED, cloud_on_contacts_updated, NULL);
    if (err == XIAOTAI_OK) err = xiaotai_event_subscribe("presence.heartbeat", cloud_on_presence_heartbeat_event, NULL);
    if (err == XIAOTAI_OK) {
        err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_CALL_SIGNAL, cloud_on_call_signal_event, NULL);
    }
    if (!err) err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_VOIP_SIGNAL, cloud_on_call_signal_event,
                                             (void *)(uintptr_t)VOIP_SIGNAL);
    if (!err) err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_ROOM_SIGNAL, cloud_on_call_signal_event,
                                             (void *)(uintptr_t)ROOM_SIGNAL);
    if (err == XIAOTAI_OK) {
        err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC, cloud_on_rtc_event, NULL);
    }
    if (err == XIAOTAI_OK) {
        err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_COMMAND, cloud_on_rtc_command_event, NULL);
    }
    if (err == XIAOTAI_OK) {
        err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_KEY, cloud_on_rtc_key_event, NULL);
    }
    if (err != XIAOTAI_OK) {
        XIAOTAI_LOGE(TAG, "live module init failed: %d", (int)err);
        live_start_cleanup_session();
        return err;
    }

    xiaotai_ui_binding_t initial_bind = {0};
    const xiaotai_identity_state_t identity = xiaotai_identity_state();
    if (identity == XIAOTAI_IDENTITY_VALID) atomic_store(&cloud_boot_health, BOOT_BOUND);
    else if (identity == XIAOTAI_IDENTITY_ABSENT || identity == XIAOTAI_IDENTITY_INCOMPLETE)
        atomic_store(&cloud_boot_health, BOOT_UNBOUND);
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
    cloud_refresh_views(NULL);
    const xiaotai_err_t snapshot = xiaotai_live_refresh_net_snapshot();
    if (!s_cloud_session || !atomic_load(&cloud_sync_ready)) return;

    cloud_coord_lock();
    if (cloud_worker.running) {
        cloud_coord_unlock();
        return;
    }
    cloud_worker.stop = false;
    cloud_worker.running = true;
    cloud_net_refresh_locked(snapshot == XIAOTAI_ERR_BUSY);
    cloud_coord_unlock();
    while (xiaotai_signal_take(&cloud_worker.done, 0U)) {}

    xiaotai_task_t task;
    const xiaotai_task_config_t cfg = {
        .name = "live_online",
        .entry = cloud_online_worker,
        .arg = s_cloud_session,
        .stack_bytes = xiaotai_mem_has_external() ? LIVE_START_WORKER_STACK_BYTES_EXTERNAL
                                                  : LIVE_START_WORKER_STACK_BYTES,
        .stack = XIAOTAI_MEM_BULK,
        .priority = LIVE_START_WORKER_PRIORITY,
        .core = XIAOTAI_CORE_ANY,
    };
    const xiaotai_err_t err = xiaotai_task_create(&cfg, &task);
    if (err != XIAOTAI_OK) {
        cloud_coord_lock();
        cloud_worker.running = false;
        cloud_coord_unlock();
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
    cloud_copy_bounded(local.chip_model, sizeof local.chip_model, fw.chip);
    cloud_copy_bounded(local.board_model, sizeof local.board_model, XIAOTAI_PROFILE_MODEL);
    cloud_copy_bounded(local.firmware_version, sizeof local.firmware_version, fw.version);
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

    cloud_coord_lock();
    const bool require_local_confirm = cloud_local_confirm_locked();
    cloud_coord_unlock();

    xiaotai_live_binding_env_t env = xiaotai_live_binding_env_production(
        s_cloud_session,
        fingerprint,
        LIVE_START_HTTP_TIMEOUT_MS,
        LIVE_START_BIND_BUDGET_MS,
        first_identity_read,
        first_identity_install,
        first_identity_hold,
        first_identity_release,
        cloud_live_bind_state_bridge,
        NULL);
    env.rebind_generation = cloud_rebind_pending;
    env.identity_generation = xiaotai_identity_generation;
    env.replace = first_identity_replace;
    env.recover = first_identity_recover;
    env.require_local_confirm = require_local_confirm;
    env.on_expiry = cloud_live_bind_expiry_bridge;
    env.bind_fetch_tts = xiaotai_cloud_service_bind_fetch_tts;
    env.headless = s_has_available_needs && !(s_available_needs & XIAOTAI_NEED_DISPLAY);
    env.voice_load = bind_voice_load;
    env.voice_start = live_voice_start;
    env.voice_stop = live_voice_stop;
    return xiaotai_live_binding_configure(&env);
}

xiaotai_err_t xiaotai_live_start_last_error(void) { return s_last_err; }

xiaotai_err_t xiaotai_live_start_online_stats(xiaotai_cloud_service_online_stats *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = (xiaotai_cloud_service_online_stats){0};
    if (!atomic_load(&cloud_sync_ready)) return XIAOTAI_ERR_INVALID_STATE;
    session_lock();
    const xiaotai_err_t err =
        s_cloud_session ? xiaotai_cloud_service_online_snapshot(s_cloud_session, out) : XIAOTAI_ERR_INVALID_STATE;
    session_unlock();
    return err;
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
    cloud_stop_online_worker();
    atomic_store(&cloud_boot_health, 0U);
    xiaotai_live_reset();
    (void)live_start_cleanup_session();
    /* Finalize settings after the last session writer has stopped. */
    if (!xiaotai_framework_active()) {
        (void)xiaotai_preferences_flush(3000);
        xiaotai_preferences_reset();
    }
    xiaotai_live_start_set_contacts_retry_base_ms(0U);
    xiaotai_live_start_set_factory_reset_timeout_ms(0U);
    xiaotai_live_start_set_bind_local_confirm(XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM != 0);
    memset(s_url, 0, sizeof(s_url));
    if (!xiaotai_framework_active()) {
        release_assembly();
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
        live_station_reset();
#endif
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
    const live_surface_io_t io = {
        .open = xiaotai_live_surface_open,
        .install = xiaotai_live_ui_surface_install,
        .uninstall = xiaotai_live_ui_surface_uninstall,
        .close = xiaotai_live_surface_close,
        .generation = xiaotai_live_business_video_generation,
        .copy = xiaotai_media_live_video_copy,
    };
    if (startup_failed("xt_live_install_surface", xt_live_install_surface(&io))) return;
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
    atomic_store(&cloud_boot_health, 0U);
    s_start_called = true;
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    live_station_start(&(xiaotai_station_service_t){
        .profiles = xiaotai_net_live_profiles,
        .row = xiaotai_net_live_profile_row,
        .submit = xiaotai_net_live_profile_submit,
        .retry = xiaotai_net_live_retry,
    });
#endif
    if (!s_options.ui_app) (void)xiaotai_live_options_resolve(NULL, &s_options);
    start_application(url, boot);
    if (s_last_err != XIAOTAI_OK && !xiaotai_framework_active()) release_assembly();
    atomic_fetch_or(&cloud_boot_health, s_last_err == XIAOTAI_OK ? BOOT_STARTED : BOOT_FAILED);
}

#ifndef XIAOTAI_CUSTOM_LIVE_ENTRY
void xiaotai_esp_app_start(const char *url, void (*boot)(void)) {
    xiaotai_app_start(url, boot);
}
#endif
