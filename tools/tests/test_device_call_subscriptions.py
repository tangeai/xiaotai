"""Replay the device-call connection and media subscription boundaries."""

import re
import unittest

from test_s3_product_regressions import ROOT, function, run_c
from test_s3_voip_audio import COMMON

RUNTIME = ROOT / "platforms/esp-idf/components/starter_runtime/src/starter_runtime.c"
ESP = ROOT / "platforms/esp-idf/components/starter_tirtc/src/starter_tirtc.c"
BK = ROOT / "platforms/beken/runtime/src/xiaotai_tirtc.c"


class DeviceCallSubscriptions(unittest.TestCase):
    def test_native_voice_releases_next_connect_reserve_until_hangup(self):
        source = RUNTIME.read_text()
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#define ESP_OK 0
#define ESP_LOGW(...) ((void)0)
typedef int esp_err_t;
typedef enum {
    STARTER_RUNTIME_WAITING, STARTER_RUNTIME_CALL_CONNECTING, STARTER_RUNTIME_CALL_ACTIVE,
    STARTER_RUNTIME_AI_ACTIVE,
} starter_runtime_state_t;
static starter_runtime_state_t state=STARTER_RUNTIME_CALL_CONNECTING;
static starter_runtime_state_t session_state(void){return state;}
static bool s_call_video,s_call_wechat,s_external_reserve_deferred;
static bool s_mqtt_suspended_for_connect=true;
static int64_t s_mqtt_resume_due_ms;
static void *s_external_connect_reserve;
static unsigned reserved,resumed,released;
static int reserve_error;
static int64_t now_ms(void){return 200;}
static int starter_runtime_arm_external_connect_reserve(void){
    reserved++;
    if (!reserve_error) s_external_connect_reserve=&reserved;
    return reserve_error;
}
static int platform_client_resume_mqtt_after_realtime(void){resumed++;return 0;}
static void heap_caps_free(void *ptr){assert(ptr==&reserved);released++;}
''' + function(source, "resume_suspended_mqtt") + function(source, "resume_mqtt_after_external_connect") + r'''
int main(void){
    /* The mixed-page HIL callee has already released 17 KiB for this connection. */
    resume_mqtt_after_external_connect();
    assert(resumed==1 && reserved==0 && !s_mqtt_suspended_for_connect);
    assert(!s_external_connect_reserve && s_external_reserve_deferred && !s_mqtt_resume_due_ms);
    state=STARTER_RUNTIME_CALL_ACTIVE;
    resume_mqtt_after_external_connect();
    assert(resumed==1 && reserved==0);
    state=STARTER_RUNTIME_WAITING;
    reserve_error=-1;
    resume_mqtt_after_external_connect();
    assert(reserved==1 && s_external_reserve_deferred && s_mqtt_resume_due_ms==1200);
    reserve_error=0;
    resume_mqtt_after_external_connect();
    assert(reserved==2 && s_external_connect_reserve && !s_external_reserve_deferred);
    assert(resumed==1 && !s_mqtt_resume_due_ms);
    /* The inbound P2P transport used by a native caller did not suspend MQTT. */
    state=STARTER_RUNTIME_CALL_CONNECTING;
    resume_mqtt_after_external_connect();
    assert(released==1 && !s_external_connect_reserve && s_external_reserve_deferred);
    assert(resumed==1);
    state=STARTER_RUNTIME_WAITING;
    resume_mqtt_after_external_connect();
    assert(reserved==3 && s_external_connect_reserve && !s_external_reserve_deferred);
    for (int video=0;video<=1;video++) {
        state=STARTER_RUNTIME_CALL_CONNECTING;
        s_call_video=video;
        s_call_wechat=!video;
        s_mqtt_suspended_for_connect=true;
        s_external_connect_reserve=NULL;
        resume_mqtt_after_external_connect();
        assert(s_external_connect_reserve && !s_external_reserve_deferred);
    }
    assert(reserved==5 && resumed==3);
}
''')

    def test_immediate_external_reconnect_rearms_after_mqtt_yields_heap(self):
        source = RUNTIME.read_text()
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#define ESP_OK 0
#define ESP_LOGW(...) ((void)0)
#define ESP_LOGE(...) ((void)0)
#define ESP_LOGI(...) ((void)0)
typedef int esp_err_t;
static bool s_external_reserve_deferred=true,s_mqtt_suspended_for_connect,mqtt_running=true;
static int64_t s_mqtt_resume_due_ms=1200;
static void *s_external_connect_reserve;
static bool heap_available=true, can_suspend=true;
static unsigned allocations,suspends,resumes,releases;
static int64_t now_ms(void){return 200;}
static int starter_runtime_arm_external_connect_reserve(void)
{
    allocations++;
    if (mqtt_running || !heap_available) return -1;
    s_external_connect_reserve=&allocations;
    return ESP_OK;
}
static int platform_client_suspend_mqtt_for_realtime(void)
{
    assert(mqtt_running);
    suspends++;
    if (!can_suspend) return -1;
    mqtt_running=false;
    return ESP_OK;
}
static int platform_client_resume_mqtt_after_realtime(void)
{
    assert(!mqtt_running);
    resumes++;
    mqtt_running=true;
    return ESP_OK;
}
static void heap_caps_free(void *ptr)
{
    assert(!mqtt_running && ptr==&allocations);
    releases++;
}
''' + function(source, "resume_suspended_mqtt") + function(source, "suspend_mqtt_for_external_connect") + r'''
int main(void)
{
    can_suspend=false;
    assert(!suspend_mqtt_for_external_connect());
    assert(mqtt_running && !allocations && !releases && suspends==1);
    can_suspend=true;
    heap_available=false;
    assert(!suspend_mqtt_for_external_connect());
    assert(mqtt_running && resumes==1 && s_external_reserve_deferred);
    assert(!s_mqtt_suspended_for_connect && s_mqtt_resume_due_ms==1200 && !releases);
    heap_available=true;
    assert(suspend_mqtt_for_external_connect());
    assert(!mqtt_running && s_mqtt_suspended_for_connect && !s_mqtt_resume_due_ms);
    assert(allocations==2 && releases==1 && !s_external_connect_reserve);
    assert(!s_external_reserve_deferred && suspends==3);
    assert(suspend_mqtt_for_external_connect() && allocations==2 && releases==1);
}
''')

    def test_bk_device_call_audio_requires_both_subscription_directions(self):
        source = BK.read_text()
        subscribe = function(source, "subscribe_device_call_audio")
        run_c(r'''
#include <assert.h>
#include <stddef.h>
#include <stdatomic.h>
#include "xiaotai_call_media.h"
#define CONNECTION_STREAM 1
#define CONNECTION_CALL 2
#define CONNECTION_VOIP 3
#define CONNECTION_ROOM 4
#define CONNECTION_AI 5
#define STREAM_UP_AUDIO_ID 10
#define STREAM_UP_VIDEO_ID 11
#define VOIP_AUDIO_ID 0
#define VOIP_VIDEO_ID 1
#define ROOM_AUDIO_ID 1
#define AI_AUDIO_ID 1
#define TIRTC_AUDIO_ALAW 1
#define TIRTC_AUDIO_OPUS 4
#define TIRTC_AUDIOSAMPLE_8K16B1C 0
#define TIRTC_AUDIOSAMPLE_16K16B1C 1
#define TIRTC_E_BUSY -1
#define TIRTC_E_INVALID_HANDLE -2
#define BK_OK 0
#define MEDIA_EVENT_VIDEO_START 1
#define BK_LOGW(...) ((void)0)
#define BK_LOGI(...) ((void)0)
typedef void *tirtc_conn_t;
typedef int connection_mode_t;
typedef struct { unsigned stream_id,media,flags,ts,length; } TIRTCFRAMEINFO;
static atomic_uintptr_t s_connection = 1;
static atomic_int s_connection_mode = CONNECTION_CALL;
static atomic_bool s_active_disconnect_queued, s_audio_subscribed, s_video_subscribed;
static atomic_uint s_received_audio_frames, s_rejected_audio_frames;
static atomic_uint s_call_audio_rx_generation;
static uint32_t generation = 7;
static int receives, sends, subscribe_result, video_starts;
static bool connection_matches(tirtc_conn_t c) { return atomic_load(&s_connection) == (uintptr_t)c; }
static uint32_t xiaotai_tirtc_generation(void) { return generation; }
static bool voip_video_selected(uint32_t gen) { assert(false); return false; }
static int normalize_tirtc_result(int rc) { return rc < 0 ? rc : 0; }
static int TiRtcSubscribeAudio(tirtc_conn_t c, uint8_t id) {
    assert(c == (void *)1 && id == 10); return subscribe_result;
}
static int TiRtcSendAudioStream(tirtc_conn_t c, const TIRTCFRAMEINFO *f, const void *data) {
    assert(c == (void *)1 && f->stream_id == 10 && data);
    sends++; return 0;
}
static bool queue_media_event(int event, tirtc_conn_t c, uint32_t gen, int rc) {
    video_starts++; return true;
}
static void xiaotai_audio_set_uplink_enabled(bool value) {}
static void echo_diag_audio_rx(connection_mode_t mode, const TIRTCFRAMEINFO *f) {}
static int xiaotai_audio_play_opus_stream(void *data, unsigned length, unsigned ts, unsigned id) {
    assert(false); return -1;
}
static int xiaotai_audio_play_alaw(const uint8_t *data, size_t length) { receives++; return 0; }
''' + subscribe + "".join(function(source, name) for name in (
            "send_encoded_audio", "on_audio", "on_subscribe_audio", "on_unsubscribe_audio",
            "on_subscribe_video",
        )) + r'''
int main(void) {
    uint8_t audio[160] = {0};
    TIRTCFRAMEINFO frame = {.stream_id = 10, .media = TIRTC_AUDIO_ALAW, .length = sizeof(audio)};
    assert(send_encoded_audio(audio, sizeof(audio), 20, NULL) < 0 && !sends);
    assert(on_subscribe_audio((void *)1, 0) < 0);
    assert(on_subscribe_audio((void *)1, 10) == 0);
    assert(send_encoded_audio(audio, sizeof(audio), 20, NULL) == 0 && sends == 1);
    on_unsubscribe_audio((void *)1, 10);
    assert(send_encoded_audio(audio, sizeof(audio), 20, NULL) < 0 && sends == 1);
    assert(on_subscribe_video((void *)1, 11) < 0 && !video_starts);
    on_audio((void *)1, &frame, audio);
    assert(!receives);
    subscribe_result = -9;
    assert(subscribe_device_call_audio((void *)1, generation) == -9);
    on_audio((void *)1, &frame, audio);
    assert(!receives);
    subscribe_result = 0;
    assert(subscribe_device_call_audio((void *)1, generation) == 0);
    on_audio((void *)1, &frame, audio);
    assert(receives == 1);
    frame.stream_id = 14;
    on_audio((void *)1, &frame, audio);
    frame.stream_id = 10;
    on_audio((void *)2, &frame, audio);
    generation++;
    on_audio((void *)1, &frame, audio);
    assert(receives == 1);
}
''', include_dirs=(ROOT / "platforms/common/include",))

    def test_esp_only_delivers_subscribed_streams_for_the_current_call(self):
        source = ESP.read_text()
        stream_ids = "\n".join(re.findall(
            r"^#define (?:CALL_AUDIO_STREAM|AI_AUDIO_STREAM|ROOM_AUDIO_STREAM|VOIP_AUDIO_STREAM|VOIP_VIDEO_STREAM|H5_VIDEO_STREAM|H5_DOWN_VIDEO_STREAM) .*$",
            source, re.M,
        ))
        run_c(COMMON + stream_ids + r'''

#include "xiaotai_call_media.h"
#define ESP_LOGW(...) ((void)0)
#define TIRTC_AUDIO_OPUS 4
#define TIRTC_AUDIOSAMPLE_16K16B1C 1
typedef struct { unsigned stream_id, media, flags, timestamp_ms, length; } starter_tirtc_frame_t;
static unsigned audio_delivered, video_delivered;
static atomic_uint s_downlink_audio_accepted, s_downlink_audio_rejected;
static atomic_uint s_call_video_rx_generation;
static int TiRtcSubscribeVideo(tirtc_conn_t c, uint8_t id) {
    assert(c == (void *)1 && id == 11);
    return subscribe_result;
}
static void audio(int mode, uint32_t generation, const starter_tirtc_frame_t *frame,
                  void *data, void *ctx) {
    assert(mode == STARTER_TIRTC_CALL && generation == 7 && data);
    audio_delivered++;
}
static void video(int mode, uint32_t generation, const starter_tirtc_frame_t *frame,
                  void *data, void *ctx) {
    assert(mode == STARTER_TIRTC_CALL && generation == 7 && data);
    video_delivered++;
}
static struct {
    void (*on_audio)(int, uint32_t, const starter_tirtc_frame_t *, void *, void *);
    void (*on_video)(int, uint32_t, const starter_tirtc_frame_t *, void *, void *);
    void *user_data;
} s_handlers = {audio, video, NULL};
''' + "".join(function(source, name) for name in (
            "audio_stream_for_mode", "video_stream_for_mode", "down_video_stream_for_mode",
            "starter_tirtc_subscribe_call_audio", "starter_tirtc_subscribe_call_video",
            "on_audio", "on_video",
        )) + r'''
int main(void) {
    current_mode = STARTER_TIRTC_CALL;
    expected = 10;
    TIRTCFRAMEINFO a = { .stream_id = 10, .media = TIRTC_AUDIO_ALAW };
    TIRTCFRAMEINFO v = { .stream_id = 11 };
    subscribe_result = -9;
    assert(starter_tirtc_subscribe_call_audio() == -9);
    assert(starter_tirtc_subscribe_call_video() == -9);
    on_audio((void *)1, &a, "a");
    on_video((void *)1, &v, "v");
    assert(!audio_delivered && !video_delivered);
    subscribe_result = 0;
    assert(starter_tirtc_subscribe_call_audio() == 0);
    on_audio((void *)1, &a, "a");
    on_video((void *)1, &v, "v");
    assert(audio_delivered == 1 && !video_delivered);
    assert(starter_tirtc_subscribe_call_video() == 0);
    on_video((void *)1, &v, "v");
    a.stream_id = 14;
    v.stream_id = 15;
    on_audio((void *)1, &a, "a");
    on_video((void *)1, &v, "v");
    a.stream_id = 10;
    v.stream_id = 11;
    on_audio((void *)2, &a, "a");
    on_video((void *)2, &v, "v");
    s_active_generation = 8;
    on_audio((void *)1, &a, "a");
    on_video((void *)1, &v, "v");
    assert(audio_delivered == 1 && video_delivered == 1);

    current_mode = STARTER_TIRTC_VOIP;
    v.stream_id = 1;
    on_video((void *)1, &v, "v");
    assert(video_delivered == 1);
    assert(starter_tirtc_subscribe_call_video() == TIRTC_E_INVALID_PARAMETER);
}
''', include_dirs=(ROOT / "platforms/common/include",))

    def test_esp_peer_subscription_controls_sending(self):
        source = ESP.read_text()
        run_c(COMMON + r'''
#undef CONFIG_IDF_TARGET_ESP32P4
#define CONFIG_IDF_TARGET_ESP32P4 1
static atomic_bool s_video_subscribed;
static bool starter_tirtc_connected(void) { return s_connection != 0; }
''' + function(source, "starter_tirtc_audio_ready") +
              function(source, "starter_tirtc_video_ready") + r'''
int main(void) {
    current_mode = STARTER_TIRTC_CALL;
    assert(!starter_tirtc_audio_ready() && !starter_tirtc_video_ready());
    s_audio_subscribed = true;
    assert(starter_tirtc_audio_ready() && !starter_tirtc_video_ready());
    s_video_subscribed = true;
    assert(starter_tirtc_audio_ready() && starter_tirtc_video_ready());
    s_audio_subscribed = false;
    s_video_subscribed = false;
    assert(!starter_tirtc_audio_ready() && !starter_tirtc_video_ready());
    current_mode = STARTER_TIRTC_VOIP;
    assert(starter_tirtc_audio_ready() && starter_tirtc_video_ready());
    s_connection = 0;
    assert(!starter_tirtc_audio_ready() && !starter_tirtc_video_ready());
}
''')

    def test_esp_caller_and_callee_subscribe_before_opening_the_call(self):
        source = RUNTIME.read_text()
        start = source.index("        if (event->mode == STARTER_TIRTC_CALL && !s_call_outgoing)")
        end = source.index("        } else {", start)
        callee = source[start:end] + "        }"
        adapter = function(source, "subscribe_device_call_media")
        run_c(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#define STARTER_RUNTIME_CALL_CONNECTING 1
#define STARTER_TIRTC_CALL 4
#define CALL_COMMAND_CONNECT 0x2000
#define CALL_PEER_MEDIA_SETTLE_MS 300
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_INVALID_STATE -2
#define ESP_LOGE(...) ((void)0)
#define ESP_LOGI(...) ((void)0)
typedef int starter_runtime_state_t;
struct event { int mode; };
static bool s_call_wechat, s_call_outgoing, s_call_peer_answered, s_call_p2p_connected;
static bool s_call_waiting_confirm, s_call_video;
static int s_session, order, failure, finished;
static int64_t clock_ms, s_call_peer_media_due_ms;
static int64_t now_ms(void) { return clock_ms; }
static uint32_t s_connection_generation = 7;
static const char s_call_room_id[] = "room";
static void expect_step(int step) { assert(order++ == step); }
static int starter_tirtc_subscribe_call_audio(void) { expect_step(0); return failure == 1 ? -9 : 0; }
static int starter_tirtc_subscribe_call_video(void) { expect_step(1); return failure == 2 ? -8 : 0; }
static int starter_tirtc_send_command(unsigned cmd, const char *data, unsigned size) {
    assert(cmd == CALL_COMMAND_CONNECT && data && size);
    expect_step(s_call_video ? 2 : 1);
    return 0;
}
static int starter_media_start(int mode, uint32_t generation) {
    assert(mode == STARTER_TIRTC_CALL && generation == 7);
    expect_step(1 + s_call_video + !s_call_outgoing);
    return 0;
}
static void finish_session(int error) { assert(error < 0); finished++; }
static void finish_call_session(int error, const char *message) {
    assert(message); finish_session(error);
}
static starter_runtime_state_t session_state(void) { return STARTER_RUNTIME_CALL_CONNECTING; }
static uint32_t session_generation(void) { return 7; }
static void xiaotai_runtime_media_started(int *session, uint32_t generation) {
    assert(session == &s_session && generation == 7);
}
static void publish_state(void) {}
''' + adapter + function(source, "maybe_activate_outgoing_device_call") + r'''
static void connect_callee(struct event *event) {
''' + callee + r'''
}
int main(void) {
    struct event event = {STARTER_TIRTC_CALL};
    for (int outgoing = 0; outgoing <= 1; ++outgoing) {
        for (int video = 0; video <= 1; ++video) {
            for (failure = 0; failure <= 1 + video; ++failure) {
                order = finished = 0;
                clock_ms = 100;
                s_call_peer_media_due_ms = 0;
                s_call_outgoing = outgoing;
                s_call_video = video;
                s_call_waiting_confirm = true;
                s_call_peer_answered = true;
                s_call_p2p_connected = true;
                if (outgoing) {
                    maybe_activate_outgoing_device_call("p2p");
                    assert(order == 0 && finished == 0);
                    s_call_waiting_confirm = false;
                    maybe_activate_outgoing_device_call("command");
                } else {
                    connect_callee(&event);
                }
                assert(order == (failure ? failure : 2 + video + !outgoing));
                assert(s_call_waiting_confirm == (!outgoing && failure != 0));
                assert(finished == (failure != 0));
            }
        }
    }
    order = finished = failure = 0;
    s_call_outgoing = s_call_peer_answered = s_call_p2p_connected = s_call_waiting_confirm = true;
    s_call_video = false;
    s_call_peer_media_due_ms = 0;
    clock_ms = 1000;
    maybe_activate_outgoing_device_call("p2p");
    assert(order == 0 && s_call_peer_media_due_ms == 1300);
    clock_ms = 1299;
    maybe_activate_outgoing_device_call("cloud-answer");
    assert(order == 0);
    clock_ms = 1300;
    maybe_activate_outgoing_device_call("peer-media-timeout");
    assert(order == 2 && !finished && !s_call_waiting_confirm && !s_call_peer_media_due_ms);
}
''')


if __name__ == "__main__":
    unittest.main()
