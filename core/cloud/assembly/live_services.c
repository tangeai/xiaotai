// SPDX-License-Identifier: MIT
/* Cloud-to-business callbacks and their owner-thread subscriptions. */
#include "live_services.h"
#include "../../live/feature_defaults.h"
#include "online_runtime.h"
#include "xiaotai/live_provider.h"
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
#include "local.h"
#endif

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
    /* Stream omits absent directions. Calls explicitly withdraw them with
     * empty arrays, and VoIP always describes both directions. */
    if (out->stream.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE)
        out->stream.up_video = XIAOTAI_CLOUD_SERVICE_CODEC_UNKNOWN;
    if (out->stream.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE)
        out->stream.down_video = XIAOTAI_CLOUD_SERVICE_CODEC_UNKNOWN;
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

xiaotai_err_t live_services_subscribe(void)
{
    xiaotai_err_t err = XIAOTAI_OK;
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
    return err;
}
