// SPDX-License-Identifier: MIT
/* L2 live assembly. The framework owner publishes cached views and routes
 * events. The online worker serializes binding, login, profile and contacts.
 * It rotates revoked sessions. Join it before teardown. Keep startup separate from
 * the bare-metal core/cloud/src probe and the desk business library. */
#include "live_start.h"
#include "cloud_policy.h"
#include "../../live/feature_defaults.h"
#include "../station/live_station.h"
#if defined(XIAOTAI_LIVE_SURFACE_IO) && XIAOTAI_LIVE_SURFACE_IO
#include "live_surface_io.h"
#endif

#include "xiaotai/live_provider.h"
#include "online_runtime.h"
#include "xiaotai/identity_provider.h"
#include "live_binding_prompt.h"
#include "xiaotai/app_start.h"
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
#include "local.h"
#endif
#include "xiaotai/at.h"
#include "xiaotai/preferences.h"
#include "xiaotai/cloud_live.h"
#include "xiaotai/live_business.h"
#include "xiaotai/net_link.h"

/* Binding has its own request IDs. Only the owner maps its single active
 * request to the same monotonically increasing media IDs as call tones. */
static uint64_t s_voice_request, s_voice_prompt;

#if defined(XIAOTAI_LOCAL_WECHAT_GUIDE) && XIAOTAI_LOCAL_WECHAT_GUIDE
#include "local_guide.h"
#endif

static xiaotai_err_t s_last_err = XIAOTAI_OK;
atomic_bool cloud_sync_ready;
atomic_uint cloud_boot_health;
static atomic_uint accepted_identity;

static enum { IDLE, BEGUN, PREPARING, PREPARED } attempt;
static enum { CLEAN, SELECTED, ATTACHED, DRAINING, RETAINED } resources;

/* The online worker publishes the identity before setting the acceptance bit.
 * A later identity invalidation can precede the owner's disconnect event. */
void cloud_accept_profile_locked(uint32_t identity)
{
    atomic_store(&accepted_identity, identity);
    atomic_fetch_or(&cloud_boot_health, BOOT_PROFILE_ACCEPTED);
}

xiaotai_cloud_live_health_t xiaotai_cloud_live_health(void)
{
    const uint32_t identity = xiaotai_identity_generation();
    const unsigned flags = atomic_load(&cloud_boot_health);
    return (xiaotai_cloud_live_health_t){
        .startup = flags & BOOT_FAILED ? XIAOTAI_CLOUD_LIVE_FAILED :
                   flags & BOOT_STARTED ? XIAOTAI_CLOUD_LIVE_STARTED : XIAOTAI_CLOUD_LIVE_PENDING,
        .binding = flags & BOOT_BOUND ? XIAOTAI_CLOUD_LIVE_BOUND :
                   flags & BOOT_UNBOUND ? XIAOTAI_CLOUD_LIVE_UNBOUND : XIAOTAI_CLOUD_LIVE_UNKNOWN,
        .profile_accepted = (flags & BOOT_PROFILE_ACCEPTED) &&
                            identity == atomic_load(&accepted_identity) &&
                            identity == xiaotai_identity_generation(),
    };
}

static char s_url[XIAOTAI_CLOUD_LIVE_URL_MAX];
static xiaotai_cloud_service_session *s_cloud_session;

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
    xiaotai_firmware_t fw = {.version = NULL};
    xiaotai_firmware(&fw);
    cloud_copy_bounded(diag.firmware_version, sizeof diag.firmware_version,
                       fw.version && *fw.version ? fw.version : "unknown");
    xiaotai_mem_stats_t stats = {.total = 0};
    xiaotai_mem_stats(XIAOTAI_MEM_INTERNAL, &stats);
    diag.internal_free_bytes = sat_u32(stats.free);
    diag.internal_min_free_bytes = sat_u32(stats.minimum_free);
    if (diag.has_external_mem) {
        xiaotai_mem_stats(XIAOTAI_MEM_BULK, &stats);
        diag.bulk_free_bytes = sat_u32(stats.free);
    }
    if (atomic_load(&cloud_sync_ready) && xiaotai_mutex_lock(&s_session_lock, 0U)) {
        xiaotai_cloud_service_online_stats sample = {.connected = false};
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
static int32_t s_diag_net_state; /* Owner only. Never used to infer connectivity or faults. */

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
    if (!strcmp(event->name, "net.state")) {
        /* Always read the current snapshot, with the same BUSY retry as
         * provisioning. The event value alone cannot identify fault changes. */
        cloud_on_net_provision_event(event, ctx);
        if (s_diag_net_state == event->args.value) {
            /* Still check for late address/MAC changes, but do not publish
             * a fresh memory sample on every duplicate notification. */
            xiaotai_timer_cancel(s_link_timer);
            refresh_link(NULL);
            return;
        }
        s_diag_net_state = event->args.value;
    }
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
    xiaotai_firmware_t fw = {.version = NULL};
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
    default: break;
#if XIAOTAI_FEATURE_WECHAT
    case VOIP_SIGNAL: live_voip_signal(&sig->voip); break;
#endif
#if XIAOTAI_FEATURE_ROOM
    case ROOM_SIGNAL: live_room_signal(&sig->room); break;
#endif
#if CORE_DEVICE_CALL
    case DEVICE_SIGNAL: (void)xiaotai_live_feed_call_signal(&sig->device); break;
#endif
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
    xiaotai_firmware_t fw = {.version = NULL};
    xiaotai_firmware(&fw);
    /* The profile requires three numeric components. The all-zero sentinel
     * uses the dev suffix so the encoder omits the unknown build number. */
    const bool has_version = version_text_valid(fw.version);
    cloud_copy_bounded(out->version, sizeof(out->version), has_version ? fw.version : "0.0.0-dev");
#ifdef XIAOTAI_LIVE_OTA_BUILD
    /* Use the same build as the OTA query, not the three-part version default. */
    if (has_version) out->build_number = XIAOTAI_LIVE_OTA_BUILD;
#endif
    cloud_copy_bounded(out->chip, sizeof(out->chip), (fw.chip && fw.chip[0]) ? fw.chip : "generic");
    cloud_copy_bounded(out->board, sizeof(out->board), XIAOTAI_PROFILE_MODEL);
    cloud_copy_bounded(out->family, sizeof(out->family), "xiaotai");
}

#if CORE_RTC
static void cloud_on_rtc_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!event || !event->data || event->size != sizeof(xiaotai_cloud_service_rtc_event)) return;
    xiaotai_cloud_service_rtc_event ev;
    memcpy(&ev, event->data, sizeof(ev));
    (void)xiaotai_live_feed_rtc_event(&ev);
}
#endif
#if XIAOTAI_FEATURE_AI_TALK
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
#endif
#if CORE_VIDEO
static void cloud_on_rtc_key_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!event || !event->data || event->size != sizeof(xiaotai_cloud_service_rtc_key_event)) return;
    xiaotai_cloud_service_rtc_key_event ev;
    memcpy(&ev, event->data, sizeof(ev));
    if (ev.generation == 0U) return;
    (void)xiaotai_media_request_key(ev.generation);
}
#endif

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

/* Advance ownership only after each phase succeeds. A busy destroy leaves
 * just the session handle to retry, never the worker or hook teardown. */
static xiaotai_err_t live_start_cleanup_session(void)
{
    if (resources == CLEAN) return XIAOTAI_OK;
    if (resources == SELECTED) {
        /* An early error can follow business installation but precede init. */
        xiaotai_live_reset();
        resources = CLEAN;
        return XIAOTAI_OK;
    }
    if (resources == ATTACHED) {
#ifdef XIAOTAI_LIVE_OTA_BUILD
        live_ota_stop();
#endif
        cloud_stop_online_worker();
        xiaotai_live_reset();
        xiaotai_live_binding_reset();
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
        live_local_sound_pause();
#endif
        resources = DRAINING;
    }
    if (resources == DRAINING) {
        if (xiaotai_live_binding_wait_workers_idle(LIVE_START_BIND_BUDGET_MS) != XIAOTAI_OK ||
            xiaotai_live_wait_workers_idle(LIVE_START_HTTP_TIMEOUT_MS + LIVE_START_CLEANUP_MARGIN_MS) != XIAOTAI_OK)
            return XIAOTAI_ERR_BUSY;
#if defined(XIAOTAI_LOCAL_WECHAT_GUIDE) && XIAOTAI_LOCAL_WECHAT_GUIDE
        /* A stopped framework has discarded queued cancellations. */
        if (!xiaotai_framework_active() || xiaotai_on_owner()) guide_preempt();
#endif
        xiaotai_live_set_system_hooks(NULL);
        xiaotai_live_set_bind_hooks(NULL);
        xiaotai_live_set_cloud(NULL, NULL);
        xiaotai_live_set_media(NULL);
        resources = RETAINED;
    }
    /* Service drains can require multiple polls. Do not hold the session
     * lock while waiting, or repeat the worker and hook teardown above. */
    bool busy = false;
    for (unsigned tries = 0U; tries < 50U; ++tries) {
        session_lock();
        if (s_cloud_session && cloud_link.stop_pending && !xiaotai_cloud_service_online_stop(s_cloud_session))
            cloud_link.stop_pending = false;
        if (s_cloud_session) (void)xiaotai_cloud_service_session_destroy(&s_cloud_session);
        busy = s_cloud_session != NULL;
        session_unlock();
        if (!busy) break;
        (void)xiaotai_signal_take(&cloud_worker.sig, 10U);
    }
    if (busy) return XIAOTAI_ERR_BUSY;
    cloud_link.stop_pending = false;
    resources = CLEAN;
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

static xiaotai_err_t create_session(void)
{
    if (s_url[0] != '\0') {
        xiaotai_cloud_service_session_options opts = {
            .http_ms = LIVE_START_HTTP_TIMEOUT_MS,
            .bind_budget_ms = LIVE_START_BIND_BUDGET_MS,
            .cleanup_margin_ms = LIVE_START_CLEANUP_MARGIN_MS,
        };
        /* Query local receive capability before profile serialization. An
         * unavailable probe must leave the conservative default intact. */
        xiaotai_media_video_capabilities_t caps;
        if (cloud_live_video_capabilities(&caps) == XIAOTAI_MEDIA_OK && !caps.down_mask && !caps.duplex_mask)
            opts.rtc_video_rx_pool = XIAOTAI_CLOUD_SERVICE_RTC_VIDEO_RX_POOL_DISABLED;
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

    return XIAOTAI_OK;
}

/* online_stop preserves a login for reconnect. Only destruction erases
 * the formal ticket, assignment and opaque contact routes. Never destroy
 * while a worker or a deferred owner drain can still borrow the handle. */
bool cloud_replace_session(xiaotai_cloud_service_session **session)
{
    if (*session) {
        if (xiaotai_live_binding_wait_workers_idle(0) || xiaotai_live_wait_workers_idle(0)) return false;
        xiaotai_live_set_cloud(NULL, NULL);
        /* An owner job could borrow the old handle after the first poll.
         * Keep it detached while that borrower finishes. */
        if (xiaotai_live_wait_workers_idle(0)) return false;
        session_lock();
        const xiaotai_err_t err = xiaotai_cloud_service_session_destroy(&s_cloud_session);
        *session = s_cloud_session;
        session_unlock();
        if (err) return false;
    }
    if (create_session()) return false;
    *session = s_cloud_session;
    const xiaotai_live_cloud_ops_t ops = xiaotai_live_cloud_ops_production();
    xiaotai_live_set_cloud(*session, &ops);
    return true;
}

static xiaotai_err_t live_module_init(void)
{
    ensure_sync();
    resources = ATTACHED;
    const xiaotai_err_t create = create_session();
    if (create) return create;

    xiaotai_live_media_ops_t media_ops = xiaotai_live_media_ops_production();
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
#if defined(XIAOTAI_LOCAL_WECHAT_GUIDE) && XIAOTAI_LOCAL_WECHAT_GUIDE
    if (s_has_available_needs && (s_available_needs & XIAOTAI_NEED_AUDIO_OUT) &&
        !(s_available_needs & XIAOTAI_NEED_DISPLAY)) {
        system_hooks.on_local_guide = guide_request;
        media_ops.prompt_start = guide_ring;
        media_ops.prompt_cancel = guide_cancel_media;
        media_ops.prepare_profile = guide_prepare;
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
        media_ops.prepare_audio = guide_audio;
#endif
    }
#endif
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
    if (!err) err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_UNBIND, cloud_on_unbind, NULL);
    if (!err) err = xiaotai_event_subscribe("live.login.revoked", cloud_on_revoked_login, NULL);
    if (!err) err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_CONTACTS_UPDATED, cloud_on_contacts_updated, NULL);
    if (err == XIAOTAI_OK) err = xiaotai_event_subscribe("presence.heartbeat", cloud_on_presence_heartbeat_event, NULL);
#if CORE_DEVICE_CALL
    if (err == XIAOTAI_OK) {
        err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_CALL_SIGNAL, cloud_on_call_signal_event, NULL);
    }
#endif
#if XIAOTAI_FEATURE_WECHAT
    if (!err) err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_VOIP_SIGNAL, cloud_on_call_signal_event,
                                             (void *)(uintptr_t)VOIP_SIGNAL);
#endif
#if XIAOTAI_FEATURE_ROOM
    if (!err) err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_ROOM_SIGNAL, cloud_on_call_signal_event,
                                             (void *)(uintptr_t)ROOM_SIGNAL);
#endif
#if CORE_RTC
    if (err == XIAOTAI_OK) {
        err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC, cloud_on_rtc_event, NULL);
    }
#endif
#if XIAOTAI_FEATURE_AI_TALK
    if (err == XIAOTAI_OK) {
        err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_COMMAND, cloud_on_rtc_command_event, NULL);
    }
#endif
#if CORE_VIDEO
    if (err == XIAOTAI_OK) {
        err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_KEY, cloud_on_rtc_key_event, NULL);
    }
#endif
    if (err != XIAOTAI_OK) {
        XIAOTAI_LOGE(TAG, "live module init failed: %d", (int)err);
        return err;
    }

    xiaotai_ui_binding_t initial_bind = {.generation = 0};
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
    s_diag_net_state = INT32_MIN;
    s_last_cloud = (xiaotai_cloud_service_online_stats){.connected = false};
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
    if (!XIAOTAI_LIVE_OTA_BUILD) return;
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

static bool live_headless(void)
{
    return s_has_available_needs && !(s_available_needs & XIAOTAI_NEED_DISPLAY);
}

static bool live_voice_start(uint64_t request, bool headless)
{
    const uint64_t prompt = live_next_prompt_generation();
    if (!bind_voice_start(prompt, headless)) return false;
    s_voice_request = request;
    s_voice_prompt = prompt;
    return true;
}

/* Replay the loaded asset locally, without fetching or storing the code
 * again. The request stays current, but each playback needs a fresh ID. */
static void live_voice_replay(const char *code, void *ctx)
{
    (void)code;
    (void)ctx;
    if (!s_voice_prompt) return;
    (void)xiaotai_media_prompt_cancel(s_voice_prompt);
    if (!live_voice_start(s_voice_request, live_headless())) s_voice_prompt = s_voice_request = 0;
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
    env.headless = live_headless();
    env.on_replay_code = live_voice_replay;
    env.bind_fetch_tts = xiaotai_cloud_service_bind_fetch_tts;
#if defined(XIAOTAI_LOCAL_WECHAT_GUIDE) && XIAOTAI_LOCAL_WECHAT_GUIDE
    env.voice_load = guide_binding_load;
#else
    env.voice_load = bind_voice_load;
#endif
    env.voice_start = live_voice_start;
    env.voice_stop = live_voice_stop;
    return xiaotai_live_binding_configure(&env);
}

xiaotai_err_t xiaotai_live_start_last_error(void) { return s_last_err; }

xiaotai_err_t xiaotai_live_start_online_stats(xiaotai_cloud_service_online_stats *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = (xiaotai_cloud_service_online_stats){.connected = false};
    if (!atomic_load(&cloud_sync_ready)) return XIAOTAI_ERR_INVALID_STATE;
    session_lock();
    const xiaotai_err_t err =
        s_cloud_session ? xiaotai_cloud_service_online_snapshot(s_cloud_session, out) : XIAOTAI_ERR_INVALID_STATE;
    session_unlock();
    return err;
}

#if defined(XIAOTAI_LIVE_SURFACE_IO) && XIAOTAI_LIVE_SURFACE_IO
bool cloud_surface_window(void) { return attempt == BEGUN; }
#endif

/* Serialized with reset and begin. If storage admission timed out, the
 * stopped owner can no longer run the timer. Keep the queue and its
 * configuration until a later reset or begin finishes the drain. */
static bool preferences_retained;

static xiaotai_err_t drain_preferences(void)
{
    const xiaotai_err_t err = xiaotai_preferences_flush(3000);
    if (err) XIAOTAI_LOGW(TAG, "preference drain failed: err=%d", (int)err);
    preferences_retained = xiaotai_preferences_pending();
    if (preferences_retained) return XIAOTAI_ERR_BUSY;
    xiaotai_preferences_reset();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_cloud_live_begin(const xiaotai_station_service_t *defaults)
{
    if (attempt != IDLE || xiaotai_framework_active()) return s_last_err = XIAOTAI_ERR_INVALID_STATE;
    if (defaults && !live_station_valid(defaults))
        return s_last_err = XIAOTAI_ERR_INVALID_ARG;
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    if (!defaults && !live_station_bound()) return s_last_err = XIAOTAI_ERR_INVALID_ARG;
#endif
    if (live_start_cleanup_session()) return s_last_err = XIAOTAI_ERR_BUSY;
    if (preferences_retained && drain_preferences()) return s_last_err = XIAOTAI_ERR_BUSY;
    live_station_start(defaults);
    resources = SELECTED;
    attempt = BEGUN;
    atomic_store(&cloud_boot_health, 0U);
    xiaotai_at_set_board(&s_live_at_board);
    return s_last_err = XIAOTAI_OK;
}

xiaotai_err_t xiaotai_cloud_live_prepare(const xiaotai_cloud_live_input_t *input,
                                         xiaotai_module_t *identity, xiaotai_module_t *live)
{
    if (attempt != BEGUN || xiaotai_framework_active()) return XIAOTAI_ERR_INVALID_STATE;
    attempt = PREPARING;
    if (!input || !identity || !live || identity == live) return XIAOTAI_ERR_INVALID_ARG;
    const size_t len = strnlen(input->url, sizeof input->url);
    if (len == sizeof input->url) return XIAOTAI_ERR_INVALID_SIZE;
    memcpy(s_url, input->url, len + 1);
    s_available_needs = input->available_needs;
    s_has_available_needs = true;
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
    const xiaotai_err_t err = xiaotai_identity_configure(&k_legacy_identity);
    if (err) return err;
#endif

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    const xiaotai_err_t choices = live_choices_configure();
    if (choices) return choices;
#endif
    *identity = (xiaotai_module_t){
        .name = "identity",
        .init = xiaotai_engine_identity_init,
    };
    /* The framework borrows this table until reset. Prepare runs only
     * while stopped. A partial explicit ranking leaves omitted domains tied. */
    static xiaotai_priority_t priorities[] = {
        {"call", 0}, {"ai", 0}, {"room", 0}, {"view", 0}, {NULL, 0}, {NULL, 0}, {NULL, 0},
    };
    const xiaotai_arbitration_policy_t *arb = &g_xiaotai_product_policy.arbitration;
    static const uint8_t presets[][XIAOTAI_ARB_DOMAIN_COUNT] = {
        [XIAOTAI_ARB_POLICY_PHONE] = {0, 0, 10, 3, 4, 5},
        [XIAOTAI_ARB_POLICY_DOORBELL] = {6, 5, 4, 3, 2, 1},
        [XIAOTAI_ARB_POLICY_CARE] = {5, 6, 4, 1, 3, 2},
    };
    const uint8_t *rank = arb->priority_rank;
    size_t i = 0;
    while (i < XIAOTAI_ARB_DOMAIN_COUNT && !rank[i]) ++i;
    if (i == XIAOTAI_ARB_DOMAIN_COUNT)
        rank = presets[(unsigned)arb->policy < XIAOTAI_ARB_POLICY_CUSTOM ? arb->policy : XIAOTAI_ARB_POLICY_PHONE];
    const bool extended = rank != presets[XIAOTAI_ARB_POLICY_PHONE];
    uint8_t adjusted[XIAOTAI_ARB_DOMAIN_COUNT];
    if (extended) {
        /* Reserve 1 for background observation. Count lower ranks instead
         * of adding to the raw byte so ties and UINT8_MAX remain valid. */
        for (size_t domain = 0; domain < XIAOTAI_ARB_DOMAIN_COUNT; ++domain) {
            adjusted[domain] = 2;
            for (size_t other = 0; other < XIAOTAI_ARB_DOMAIN_COUNT; ++other)
                if (rank[other] < rank[domain]) ++adjusted[domain];
        }
        rank = adjusted;
    }
    priorities[0].priority = rank[XIAOTAI_ARB_DOMAIN_CALL];
    priorities[1].priority = rank[XIAOTAI_ARB_DOMAIN_AI_TALK];
    priorities[2].priority = rank[XIAOTAI_ARB_DOMAIN_ROOM];
    priorities[3].priority = rank[XIAOTAI_ARB_DOMAIN_LIVE_VIEW];
    priorities[4] = (xiaotai_priority_t){extended ? "alarm" : NULL, rank[XIAOTAI_ARB_DOMAIN_ALARM]};
    priorities[5] = (xiaotai_priority_t){extended ? "emergency" : NULL, rank[XIAOTAI_ARB_DOMAIN_EMERGENCY]};
    *live = (xiaotai_module_t){
        .name = "live",
        .init = live_module_init,
        .start = live_module_start,
        .activities = priorities,
    };
    attempt = PREPARED;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_cloud_live_finish(xiaotai_err_t result)
{
    if (attempt == IDLE || (!result && attempt != PREPARED)) return XIAOTAI_ERR_INVALID_STATE;
    attempt = IDLE;
    s_last_err = result;
    atomic_fetch_or(&cloud_boot_health, result ? BOOT_FAILED : BOOT_STARTED);
    return result ? live_start_cleanup_session() : XIAOTAI_OK;
}

xiaotai_err_t xiaotai_cloud_live_reset(void)
{
    if (attempt != IDLE) return XIAOTAI_ERR_INVALID_STATE;
#if defined(XIAOTAI_LIVE_SURFACE_IO) && XIAOTAI_LIVE_SURFACE_IO
    if (cloud_surface_held()) return XIAOTAI_ERR_INVALID_STATE;
#endif
    xiaotai_err_t cleanup = live_start_cleanup_session();
#if defined(XIAOTAI_LOCAL_WECHAT_GUIDE) && XIAOTAI_LOCAL_WECHAT_GUIDE
    /* The active reset may have reached CLEAN before the framework
     * discarded both the deferred retirement and its fallback timer. */
    if (!xiaotai_framework_active()) guide.retiring = 0;
    if (!xiaotai_framework_active() || xiaotai_on_owner()) (void)guide_preempt();
#endif
    atomic_store(&cloud_boot_health, 0U);
    /* Finalize settings after the last session writer has stopped. */
    if (!xiaotai_framework_active() && drain_preferences()) cleanup = XIAOTAI_ERR_BUSY;
    xiaotai_live_start_set_contacts_retry_base_ms(0U);
    xiaotai_live_start_set_factory_reset_timeout_ms(0U);
    xiaotai_live_start_set_bind_local_confirm(XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM != 0);
    memset(s_url, 0, sizeof(s_url));
    if (!xiaotai_framework_active()) live_station_reset();
    s_last_err = XIAOTAI_OK;
    s_available_needs = 0U;
    s_has_available_needs = false;
    return cleanup;
}

#ifndef XIAOTAI_CUSTOM_LIVE_ENTRY
void xiaotai_esp_app_start(const char *url, void (*boot)(void)) {
    xiaotai_app_start(url, boot);
}
#endif
