#include "xiaotai_device_core.h"

#include <string.h>

enum { OFFER_TIMEOUT_MS = 30000, CONNECT_TIMEOUT_MS = 25000, CLOSE_TIMEOUT_MS = 2000 };

static bool current(const xiaotai_device_core_t *core, uint32_t generation)
{
    return (core->runtime.owner == XIAOTAI_OWNER_DEVICE_CALL ||
            core->runtime.owner == XIAOTAI_OWNER_WECHAT_VOIP) && core->runtime.generation == generation;
}

static bool pending(const xiaotai_device_core_t *core, uint32_t generation)
{
    return xiaotai_runtime_has_incoming(&core->runtime) &&
           core->runtime.pending_generation == generation;
}

static bool audio_available(const xiaotai_device_core_t *core)
{
    return core->capture_available && core->playback_available;
}

static const char *offer_room(const xiaotai_device_core_t *core)
{
    return core->call.voip.room_id[0] ? core->call.voip.room_id : core->call.device.room_id;
}

static void reset_call(xiaotai_device_core_t *core)
{
    xiaotai_call_state_clear_device(&core->call);
    xiaotai_call_state_clear_voip(&core->call);
    core->cancel_outbound = false;
    core->rtc_requested = false;
    core->transport_ready = false;
    core->uplink_ready = false;
    core->downlink_ready = false;
}

static void end_call(xiaotai_device_core_t *core, uint32_t now, const char *reason)
{
    const uint32_t generation = core->runtime.generation;
    const bool cancel = core->call.device.outbound && core->runtime.state == XIAOTAI_STATE_CALL_CONNECTING;
    if (!current(core, generation) ||
        !xiaotai_runtime_begin_ending(&core->runtime, generation, now, CLOSE_TIMEOUT_MS)) return;
    if (core->runtime.owner == XIAOTAI_OWNER_WECHAT_VOIP)
        xiaotai_call_state_mark_voip_stale(&core->call, core->call.voip.call_id, now + 60000U);
    core->cancel_outbound = cancel;
    core->port.close_call(core->port.context, generation);
    if (!reason || !core->online) return;
    if (core->call.device.room_id[0])
        core->port.notify_end(core->port.context, core->call.device.room_id, reason, true);
    else if (core->call.voip.room_id[0] && !core->transport_ready &&
             (!strcmp(reason, "hangup") || !strcmp(reason, "timeout")))
        core->port.notify_end(core->port.context, core->call.voip.room_id, reason, true);
}

void xiaotai_device_core_init(xiaotai_device_core_t *core, const xiaotai_device_call_port_t *port)
{
    *core = (xiaotai_device_core_t){.port = *port};
    xiaotai_runtime_init(&core->runtime);
    xiaotai_call_state_init(&core->call);
}

void xiaotai_device_core_online(xiaotai_device_core_t *core, bool online, uint32_t now)
{
    core->online = online;
    if (online) return;
    if (xiaotai_runtime_cancel_incoming(&core->runtime, NULL)) reset_call(core);
    end_call(core, now, NULL);
}

void xiaotai_device_core_audio(xiaotai_device_core_t *core, bool capture, bool playback, uint32_t now)
{
    core->capture_available = capture;
    core->playback_available = playback;
    if (!audio_available(core)) end_call(core, now, "media_unavailable");
}

bool xiaotai_device_core_dial(xiaotai_device_core_t *core, bool wechat, const char *target, uint32_t now)
{
    if (!core->online || !audio_available(core) || !xiaotai_runtime_home_allowed(&core->runtime))
        return false;
    if (!(wechat ? xiaotai_call_state_begin_voip_outbound(&core->call, target) :
                   xiaotai_call_state_begin_device_outbound(&core->call, target))) return false;
    if (!xiaotai_runtime_begin(&core->runtime,
            wechat ? XIAOTAI_OWNER_WECHAT_VOIP : XIAOTAI_OWNER_DEVICE_CALL, false)) return false;
    return xiaotai_runtime_arm_timeout(&core->runtime, core->runtime.generation, now, 35000);
}

bool xiaotai_device_core_dial_result(xiaotai_device_core_t *core, uint32_t generation,
                                     const char *identifier, uint32_t now)
{
    xiaotai_device_core_tick(core, now);
    if (!current(core, generation) || core->runtime.state != XIAOTAI_STATE_CALL_CONNECTING)
        return false;
    if (core->runtime.owner == XIAOTAI_OWNER_WECHAT_VOIP) {
        if (core->rtc_requested) return true; /* MQTT arrived first. */
        if (xiaotai_call_state_set_voip_call_id(&core->call, identifier)) return true;
    } else if (core->call.device.outbound &&
               xiaotai_call_state_set_device_room(&core->call, identifier)) {
        core->rtc_requested = true; /* Caller waits for the callee's P2P connection. */
        return true;
    }
    end_call(core, now, NULL);
    return false;
}

bool xiaotai_device_core_voip(xiaotai_device_core_t *core, const char *device_id,
                              const xiaotai_signal_view_t *signal, uint32_t now)
{
    if (!core->online || signal->type != XIAOTAI_SIGNAL_VOIP_CALL_INCOMING) return false;
    xiaotai_device_core_tick(core, now);
    const bool dialing = core->runtime.owner == XIAOTAI_OWNER_WECHAT_VOIP &&
                         core->runtime.state == XIAOTAI_STATE_CALL_CONNECTING;
    const xiaotai_voip_offer_t offer = xiaotai_call_state_classify_voip(&core->call,
        dialing, now, device_id, signal->peer_id, signal->token, signal->wx_room_id,
        signal->wx_call_id, signal->wx_user_openid, signal->wx_from);
    const bool outgoing = offer == XIAOTAI_VOIP_OFFER_OUTBOUND_MATCH;
    if (!outgoing && device_id && *device_id && signal->wx_from && !strcmp(signal->wx_from, device_id))
        return false; /* A cancelled outbound callback cannot become a new incoming offer. */
    if (!outgoing && (offer != XIAOTAI_VOIP_OFFER_INCOMING ||
        !xiaotai_runtime_offer_incoming(&core->runtime, XIAOTAI_OWNER_WECHAT_VOIP, now, OFFER_TIMEOUT_MS)))
        return false;
    if (!xiaotai_call_state_accept_voip(&core->call, signal->peer_id, signal->token,
            signal->wx_room_id, signal->wx_call_id, outgoing)) return false;
    xiaotai_call_state_mark_voip_stale(&core->call, signal->wx_call_id, now + 60000U);
    if (!outgoing && signal->wx_user_openid)
        memcpy(core->call.voip.outbound_openid, signal->wx_user_openid, strlen(signal->wx_user_openid) + 1);
    if (outgoing) xiaotai_device_core_call_info(core, core->runtime.generation,
                                                signal->peer_id, signal->token, now);
    return true;
}

void xiaotai_device_core_signal(xiaotai_device_core_t *core, const xiaotai_signal_view_t *signal, uint32_t now)
{
    if (!core->online) return;
    if (signal->type == XIAOTAI_SIGNAL_CALL_ENDED) {
        if (core->call.voip.room_id[0]) {
            if (!xiaotai_call_state_matches_voip(&core->call, signal->wx_room_id) ||
                !signal->wx_room_id[0]) return;
        } else if (!core->call.device.room_id[0] || !signal->room_id || !signal->room_id[0] ||
                   !xiaotai_call_state_matches_device(&core->call, signal->room_id)) return;
        if (xiaotai_runtime_cancel_incoming(&core->runtime, NULL)) reset_call(core);
        else end_call(core, now, NULL);
        return;
    }
    if (signal->type != XIAOTAI_SIGNAL_DEVICE_CALL_INCOMING) return;
    if (xiaotai_call_state_matches_device(&core->call, signal->room_id)) return;
    xiaotai_call_state_t offer;
    xiaotai_call_state_init(&offer);
    if (!xiaotai_call_state_set_device_incoming(&offer, signal->room_id, signal->caller_id,
                                                signal->call_type)) return;
    if (xiaotai_runtime_offer_incoming(&core->runtime, XIAOTAI_OWNER_DEVICE_CALL, now, OFFER_TIMEOUT_MS))
        core->call.device = offer.device;
    else
        core->port.notify_end(core->port.context, offer.device.room_id, "busy", false);
}

bool xiaotai_device_core_accept(xiaotai_device_core_t *core, uint32_t offer, uint32_t now)
{
    xiaotai_device_core_tick(core, now);
    if (!core->online || !pending(core, offer) || !audio_available(core)) return false;
    uint32_t generation;
    if (!xiaotai_runtime_accept_incoming(&core->runtime, NULL, &generation)) return false;
    xiaotai_runtime_arm_timeout(&core->runtime, generation, now, CONNECT_TIMEOUT_MS);
    if (core->runtime.owner == XIAOTAI_OWNER_WECHAT_VOIP) {
        xiaotai_device_core_call_info(core, generation, core->call.voip.peer_id, core->call.voip.token, now);
        return core->runtime.state == XIAOTAI_STATE_CALL_CONNECTING;
    }
    if (core->port.request_info(core->port.context, generation, core->call.device.peer_id,
                               core->call.device.room_id)) return true;
    end_call(core, now, "network_error");
    return false;
}

bool xiaotai_device_core_reject(xiaotai_device_core_t *core, uint32_t offer)
{
    if (!pending(core, offer) || !xiaotai_runtime_cancel_incoming(&core->runtime, NULL)) return false;
    core->port.notify_end(core->port.context, offer_room(core), "decline", false);
    reset_call(core);
    return true;
}

void xiaotai_device_core_call_info(xiaotai_device_core_t *core, uint32_t generation,
                                  const char *peer, const char *token, uint32_t now)
{
    xiaotai_device_core_tick(core, now);
    if (!current(core, generation) || core->runtime.state != XIAOTAI_STATE_CALL_CONNECTING ||
        core->rtc_requested) return;
    core->rtc_requested = true;
    if (!peer || !*peer || !token || !*token ||
        !core->port.connect_rtc(core->port.context, generation, peer, token))
        end_call(core, now, "network_error");
}

void xiaotai_device_core_call_event(xiaotai_device_core_t *core, uint32_t generation,
                                   xiaotai_device_call_event_t event, uint32_t now)
{
    xiaotai_device_core_tick(core, now);
    if (!current(core, generation)) return;
    if (event == XIAOTAI_DEVICE_CALL_CLOSED) {
        xiaotai_runtime_finish(&core->runtime, generation);
        reset_call(core);
        return;
    }
    if (event == XIAOTAI_DEVICE_CALL_FAILED) {
        end_call(core, now, "network_error");
        return;
    }
    if (!core->rtc_requested || core->runtime.state != XIAOTAI_STATE_CALL_CONNECTING) return;
    if (event == XIAOTAI_DEVICE_CALL_TRANSPORT_READY) core->transport_ready = true;
    if (event == XIAOTAI_DEVICE_CALL_UPLINK_READY) core->uplink_ready = true;
    if (event == XIAOTAI_DEVICE_CALL_DOWNLINK_READY) core->downlink_ready = true;
    if (core->transport_ready && core->uplink_ready && core->downlink_ready) {
        if (audio_available(core) && core->port.start_audio(core->port.context, generation))
            xiaotai_runtime_media_started(&core->runtime, generation);
        else
            end_call(core, now, "media_unavailable");
    }
}

void xiaotai_device_core_hangup(xiaotai_device_core_t *core, uint32_t generation, uint32_t now)
{
    if (current(core, generation)) end_call(core, now, "hangup");
}

void xiaotai_device_core_tick(xiaotai_device_core_t *core, uint32_t now)
{
    if (xiaotai_runtime_expire_incoming(&core->runtime, now, NULL)) {
        core->port.notify_end(core->port.context, offer_room(core), "timeout", false);
        reset_call(core);
    }
    if (!current(core, core->runtime.generation) || !core->runtime.deadline_ms ||
        (int32_t)(now - core->runtime.deadline_ms) < 0) return;
    if (core->runtime.state == XIAOTAI_STATE_CALL_ENDING) {
        xiaotai_runtime_finish(&core->runtime, core->runtime.generation);
        reset_call(core);
    } else {
        end_call(core, now, "timeout");
    }
}
