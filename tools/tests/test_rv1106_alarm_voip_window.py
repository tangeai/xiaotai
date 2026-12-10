"""Replay the RV1106 WeChat answer deadline and verify its alarm-only wiring."""
import re
import unittest

from test_s3_product_regressions import ROOT, function, run_c


CORE = ROOT / "firmware/rk/rv1106/luckfox-pico-ultra-w/vendor/device-core/src"


class AlarmVoipWindowTest(unittest.TestCase):
    def test_alarm_keeps_answer_window_without_extending_regular_calls(self):
        voip = (CORE / "tirtc_voip.c").read_text(encoding="utf-8")
        timeout = re.search(r"^#define VOIP_ACCEPT_TIMEOUT_MS\s+\d+", voip, re.M).group()
        run_c(r'''
#include <assert.h>
#include <stdint.h>
''' + timeout + '\n' + function(voip, "_voip_answer_deadline_ms") + r'''
int main(void)
{
    const int64_t whip_ready = 14000;
    assert(_voip_answer_deadline_ms(whip_ready, 0) == 24000);
    assert(_voip_answer_deadline_ms(whip_ready, 10000) == 24000);
    assert(_voip_answer_deadline_ms(whip_ready, 24000) == 24000);
    assert(_voip_answer_deadline_ms(whip_ready, 25000) == 25000);
    assert(_voip_answer_deadline_ms(whip_ready, 41000) == 41000);
    return 0;
}
''')

    def test_only_alarm_dispatch_uses_dedicated_outgoing_path(self):
        main = (CORE / "main.c").read_text(encoding="utf-8")
        voip = (CORE / "tirtc_voip.c").read_text(encoding="utf-8")
        guarded = function(main, "_handle_vision_alarm")
        normal = function(main, "_dial_contact")
        self.assertIn("voip_do_outgoing_alarm_call", guarded)
        self.assertIn("voip_do_outgoing_call_ex", normal)
        self.assertNotIn("voip_do_outgoing_alarm_call", normal)
        self.assertIn('"video"', function(voip, "voip_do_outgoing_alarm_call"))

    def test_room_credential_only_sets_connecting_and_waits_for_accept_command(self):
        voip = (CORE / "tirtc_voip.c").read_text(encoding="utf-8")
        connect = function(voip, "_voip_connect_cb")
        start = function(voip, "voip_start_session_locked")
        room = function(voip, "voip_on_call_incoming")
        self.assertIn("_voip_answer_deadline_ms", connect)
        self.assertIn("connect_ctx->alarm_ring_until_ms = alarm_ring_until_ms", start)
        self.assertIn("= connect_ctx->alarm_ring_until_ms", connect)
        self.assertIn("matches_outgoing && vs->outgoing_alarm", room)
        self.assertIn("alarm_ring_until_ms, alarm_ring_until_ms ? call_id : NULL", room)
        self.assertIn("SESS_CONNECTING", connect)
        self.assertNotIn("SESS_IN_CALL", connect)
        self.assertNotIn("SESS_IN_CALL", room)
        command = function(voip, "_von_command")
        self.assertLess(command.index("cmdw == CMD_VOIP_ACCEPT"), command.index("SESS_IN_CALL"))
        self.assertIn("vs->active_hconn == hconn", command)
        self.assertIn("!vs->terminal_pending", command)
        self.assertIn("vs->session_state == SESS_CONNECTING", command)

    def test_whip_success_and_later_phone_answer_use_same_connection(self):
        voip = (CORE / "tirtc_voip.c").read_text(encoding="utf-8")
        timeout = re.search(r"^#define VOIP_ACCEPT_TIMEOUT_MS\s+\d+", voip, re.M).group()
        types = [re.search(r"typedef struct\s*\{[^{}]*\}\s*" + name + r";", voip).group()
                 for name in ("VoipConnectContext", "VoipConnectionEvent")]
        code = [function(voip, name) for name in ("_voip_answer_deadline_ms", "_voip_connect_cb", "_voip_hconn_matches",
                                                  "_von_command", "voip_expire_connection")]
        run_c(r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>

enum { SESS_IDLE, SESS_CONNECTING, SESS_IN_CALL, SESS_DISCONNECTING };
enum { VOIP_MEDIA_START_QUEUED = 1, VOIP_MEDIA_START_POLL };
enum { CMD_VOIP_ACCEPT = 0x2000, CMD_VOIP_HANGUP = 0x2001, TIRTC_SERVICE_VOIP };
typedef void *tirtc_conn_t;
typedef struct {
    pthread_mutex_t lock, control_lock;
    uint64_t connect_generation, terminal_generation;
    int64_t connect_deadline_ms, accept_deadline_ms;
    tirtc_conn_t active_hconn, terminal_hconn;
    int active_hconn_set, connect_pending, media_start_pending, terminal_pending;
    int session_with_video, session_state, force_key, active_alarm;
} VoipState;
''' + '\n'.join(types) + '\n' + timeout + r'''

static VoipState state = {.lock=PTHREAD_MUTEX_INITIALIZER, .control_lock=PTHREAD_MUTEX_INITIALIZER};
static int s_voip_callback_guard, terminal_stops, started_media, disconnected_orphans;
static int64_t test_clock;
static int remote_handle, different_handle;

#define LOG_I(...) ((void)0)
#define LOG_W(...) ((void)0)
#define LOG_E(...) ((void)0)
static VoipState *_active_voip(void) { return &state; }
static int64_t now_ms(void) { return test_clock; }
static void sdk_callback_enter(void *guard) { (void)guard; }
static void sdk_callback_leave(void *guard) { (void)guard; }
static int tirtc_runtime_bind_active_connection(int service, tirtc_conn_t hconn)
{
    assert(service == TIRTC_SERVICE_VOIP && hconn == &remote_handle);
    return 0;
}
static void _voip_disconnect_orphan(void *opaque, tirtc_conn_t hconn, uint64_t generation)
{ (void)hconn; (void)generation; (void)opaque; }
static int sdk_defer_disconnect_owned(void *guard, tirtc_conn_t hconn, uint64_t generation,
                                      void (*disconnect)(void *, tirtc_conn_t, uint64_t), void *opaque)
{
    (void)guard;
    disconnect(opaque, hconn, generation);
    ++disconnected_orphans;
    return 0;
}
static void _voip_schedule_terminal(const VoipConnectionEvent *event) { (void)event; }
static void _voip_queue_terminal(tirtc_conn_t hconn, int mode) { (void)hconn; (void)mode; }
static int _voip_stop_locked(VoipState *vs, tirtc_conn_t hconn, uint64_t generation, int mode)
{
    (void)hconn; (void)generation; (void)mode;
    assert(vs->session_state == SESS_DISCONNECTING);
    ++terminal_stops;
    vs->active_hconn_set = vs->connect_pending = 0;
    vs->session_state = SESS_IDLE;
    return 1;
}
static void _deferred_start_media(void *unused, const void *data, size_t length)
{
    (void)unused;
    assert(length == sizeof(VoipConnectionEvent));
    const VoipConnectionEvent *event = data;
    assert(event->generation == state.connect_generation && event->hconn == &remote_handle);
    ++started_media;
}
static int sdk_defer_copy_action(void *guard, void (*callback)(void *,const void *,size_t),
                                 void *opaque, const void *data, size_t length)
{
    (void)guard;
    callback(opaque, data, length);
    return 0;
}
''' + '\n'.join(code) + r'''

static void complete_whip(uint64_t generation, int64_t ring_until_ms)
{
    VoipConnectContext *ctx = calloc(1, sizeof(*ctx));
    assert(ctx);
    ctx->vs = &state;
    ctx->generation = generation;
    ctx->alarm_ring_until_ms = ring_until_ms;
    _voip_connect_cb(0, &remote_handle, ctx);
}

static void dial_and_complete_whip(int64_t ring_until_ms)
{
    state.active_hconn_set = state.media_start_pending = 0;
    state.connect_pending = 1;
    state.active_alarm = ring_until_ms > 0;
    state.session_state = SESS_CONNECTING;
    test_clock = 11000;
    complete_whip(++state.connect_generation, ring_until_ms);
    assert(state.session_state == SESS_CONNECTING && state.accept_deadline_ms > test_clock);
}

int main(void)
{
    dial_and_complete_whip(40000);
    assert(state.accept_deadline_ms == 40000 && !started_media);
    assert(!_voip_hconn_matches(&state, &remote_handle));
    test_clock = 25000;
    assert(!voip_expire_connection(&state));
    _von_command(&different_handle, CMD_VOIP_ACCEPT, NULL, 0);
    assert(state.session_state == SESS_CONNECTING && !started_media);
    _von_command(&remote_handle, CMD_VOIP_ACCEPT, NULL, 0);
    assert(state.session_state == SESS_IN_CALL && state.accept_deadline_ms == 0);
    assert(_voip_hconn_matches(&state, &remote_handle));
    _von_command(&remote_handle, CMD_VOIP_ACCEPT, NULL, 0);
    assert(started_media == 1);

    dial_and_complete_whip(40000);
    test_clock = 39999;
    assert(!voip_expire_connection(&state));
    uint64_t ended = state.connect_generation;
    test_clock = 40000;
    assert(voip_expire_connection(&state) && terminal_stops == 1);
    complete_whip(ended, 40000);
    assert(disconnected_orphans == 1 && state.session_state == SESS_IDLE);
    _von_command(&remote_handle, CMD_VOIP_ACCEPT, NULL, 0);
    assert(started_media == 1);

    dial_and_complete_whip(0);
    assert(state.accept_deadline_ms == 21000);
    assert(_voip_hconn_matches(&state, &remote_handle));
    test_clock = 21000;
    assert(voip_expire_connection(&state) && terminal_stops == 2);
    return 0;
}
''', libraries=["pthread"])

    def test_active_alarm_terminal_remembers_call_id_for_duplicate_room_notices(self):
        voip = (CORE / "tirtc_voip.c").read_text(encoding="utf-8")
        room = function(voip, "voip_on_call_incoming")
        self.assertLess(room.index("if (ignored)"), room.index("int own_outgoing_recovery"))
        self.assertIn("retire_active_alarm_locked(vs)", function(voip, "_voip_stop_locked"))
        run_c(r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define STR_COPY(field, value) snprintf(field, sizeof(field), "%s", value)
typedef struct {
    uint64_t ignored_dial_generation;
    int64_t ignored_call_until_ms;
    char active_alarm_call_id[64], ignored_call_id[64];
    int active_alarm;
} VoipState;
static int64_t now_ms(void) { return 42000; }
''' + function(voip, "retire_active_alarm_locked") + r'''
int main(void)
{
    VoipState vs = {.ignored_call_id="older", .ignored_dial_generation=8, .ignored_call_until_ms=88000};
    retire_active_alarm_locked(&vs);
    assert(!strcmp(vs.ignored_call_id,"older") && vs.ignored_dial_generation == 8);
    assert(vs.ignored_call_until_ms == 88000);
    STR_COPY(vs.active_alarm_call_id, "this-alarm");
    vs.active_alarm = 1;
    retire_active_alarm_locked(&vs);
    assert(!strcmp(vs.ignored_call_id,"this-alarm") && vs.ignored_dial_generation == 0);
    assert(vs.ignored_call_until_ms == 102000 && !vs.active_alarm && !vs.active_alarm_call_id[0]);
    return 0;
}
''')


    def test_alarm_first_video_timeout_gets_one_retry_on_same_call(self):
        voip = (CORE / "tirtc_voip.c").read_text(encoding="utf-8")
        code = [function(voip, name) for name in ("_voip_record_media_failure", "_voip_push_thread")]
        run_c(r'''
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "stream_media_timeline.h"

#define LOG_D(...) ((void)0)
#define LOG_E(...) ((void)0)
#define LOG_W(...) ((void)0)
#define STR_COPY(dst, src) snprintf(dst, sizeof(dst), "%s", src)

enum {
    AUDIO_PKT_MS_VOIP = 20, VIDEO_FPS = 15,
    DEVICE_BUSINESS_VOIP = 2, STREAM_ID_AUDIO = 1, STREAM_ID_VIDEO = 0,
    TIRTC_FRAME_FLAG_KEY_FRAME = 1,
    TIRTC_E_CONN_TIMEOUTCLOSE = -1000, TIRTC_E_CONN_REMOTECLOSE, TIRTC_E_CONN_OTHER_ERROR,
    TIRTC_E_INVALID_HANDLE, TIRTC_E_BUSY
};

typedef void *tirtc_conn_t;
typedef struct { const char *name; unsigned media, flags; } AudioFormat, VideoFormat;
typedef struct { const char *audio_locator, *audio_format, *video_locator, *video_format;
                 unsigned audio_packet_ms, business; } DeviceMediaSourceConfig;
typedef struct { int open; } DeviceMediaSource;
typedef struct { const void *data; size_t length; double duration_ms; int key_frame; } DeviceMediaPacket;
typedef struct { unsigned stream_id, media, flags; uint32_t ts, length; } TIRTCFRAMEINFO;
typedef struct {
    pthread_mutex_t lock;
    const char *audio_path, *voip_video;
    const AudioFormat *up_audio_format;
    const VideoFormat *up_video_format;
    uint64_t media_generation, connect_generation;
    tirtc_conn_t active_hconn;
    int session_with_video, active_alarm, push_running, force_key;
    int service_active, active_hconn_set, media_failure;
} VoipState;

static enum { ACTIVE, STOP_ON_TIMEOUT } stop_mode;
static VoipState *active;
static int g_stop, remote, payload;
static int64_t test_clock;
static int opened, closed, first_audio_error;
static unsigned audio_sent, video_sent, video_read, video_steps;
static unsigned audio_before_video[4];
static int video_force_key[4];
static uint32_t audio_stamp, video_stamp;
static const int *video_returns;

static int64_t now_ms(void) { return test_clock; }

static void sleep_ms(int delay)
{
    assert(delay > 0 && delay <= 50 && test_clock < 20000);
    test_clock += delay;
}

static int device_media_source_open(DeviceMediaSource *source, const DeviceMediaSourceConfig *config)
{
    assert(!opened && config->business == DEVICE_BUSINESS_VOIP && config->audio_packet_ms == 20);
    assert(!strcmp(config->audio_locator, "microphone") && !strcmp(config->video_locator, "camera"));
    ++opened;
    source->open = 1;
    return 0;
}

static int device_media_source_has_video(DeviceMediaSource *source) { return source->open; }

static int device_media_source_next_audio(DeviceMediaSource *source, DeviceMediaPacket *packet)
{
    assert(source->open && audio_sent < 50);
    if (first_audio_error && !audio_sent) return first_audio_error;
    *packet = (DeviceMediaPacket){&payload, sizeof(payload), 20.0, 0};
    return 1;
}

static int device_media_source_next_video(DeviceMediaSource *source, int force_key,
                                          DeviceMediaPacket *packet)
{
    assert(source->open && video_read < video_steps && video_read < 4);
    const unsigned index = video_read++;
    audio_before_video[index] = audio_sent;
    video_force_key[index] = force_key;
    const int result = video_returns[index];
    if (result == -ETIMEDOUT) {
        test_clock += 1600;
        if (stop_mode == STOP_ON_TIMEOUT) {
            pthread_mutex_lock(&active->lock);
            active->push_running = active->active_hconn_set = 0;
            active->active_hconn = NULL;
            pthread_mutex_unlock(&active->lock);
        }
    }
    if (result > 0) *packet = (DeviceMediaPacket){&payload, sizeof(payload), 1000.0/15, force_key};
    return result;
}

static void device_media_source_close(DeviceMediaSource *source)
{
    assert(source->open && !closed);
    ++closed;
    source->open = 0;
}

static int device_tirtc_send_audio(DeviceMediaSource *source, tirtc_conn_t hconn,
                                   TIRTCFRAMEINFO *fi, const void *data)
{
    assert(source->open && hconn == &remote && data == &payload);
    assert(fi->stream_id == STREAM_ID_AUDIO && fi->length == sizeof(payload));
    assert(fi->ts >= audio_stamp);
    audio_stamp = fi->ts;
    ++audio_sent;
    return 1;
}

static int device_tirtc_send_video(DeviceMediaSource *source, tirtc_conn_t hconn,
                                   TIRTCFRAMEINFO *fi, const void *data)
{
    assert(source->open && hconn == &remote && data == &payload);
    assert(fi->stream_id == STREAM_ID_VIDEO && fi->length == sizeof(payload));
    assert(fi->ts >= video_stamp && fi->flags == TIRTC_FRAME_FLAG_KEY_FRAME);
    video_stamp = fi->ts;
    ++video_sent;
    return 1;
}

static int _voip_mark_terminal(VoipState *vs, tirtc_conn_t connection,
                                uint64_t generation, int close_mode, void *unused)
{
    (void)vs; (void)connection; (void)generation; (void)close_mode; (void)unused;
    assert(!"unexpected SDK terminal call");
    return 0;
}
''' + '\n'.join(code) + r'''

static void run(int alarm, const int *steps, unsigned count, int audio_error, int stop,
                unsigned expected_video_reads, unsigned expected_video_sends, int expected_failure)
{
    static const AudioFormat audio = {"alaw", 1, 0};
    static const VideoFormat video = {"h264", 2, 0};
    VoipState vs = {.lock=PTHREAD_MUTEX_INITIALIZER, .audio_path="microphone", .voip_video="camera",
                    .up_audio_format=&audio, .up_video_format=&video, .session_with_video=1,
                    .media_generation=4, .connect_generation=7, .active_hconn=&remote,
                    .push_running=1, .active_hconn_set=1, .service_active=1, .active_alarm=alarm};
    active = &vs;
    test_clock = 10000;
    stop_mode = stop ? STOP_ON_TIMEOUT : ACTIVE;
    first_audio_error = audio_error;
    opened = closed = 0;
    audio_sent = video_sent = video_read = audio_stamp = video_stamp = 0;
    memset(audio_before_video, 0, sizeof(audio_before_video));
    memset(video_force_key, 0, sizeof(video_force_key));
    video_returns = steps;
    video_steps = count;
    _voip_push_thread(&vs);
    assert(opened == 1 && closed == 1 && !vs.push_running);
    assert(video_read == expected_video_reads && video_sent == expected_video_sends);
    assert(vs.media_failure == expected_failure);
    pthread_mutex_destroy(&vs.lock);
}

int main(void)
{
    const int recovery[] = {-ETIMEDOUT, 1, 0};
    const int twice[] = {-ETIMEDOUT, -ETIMEDOUT};
    const int running[] = {1, -ETIMEDOUT};
    const int hard_failure[] = {-EIO};

    run(1, recovery, 3, 0, 0, 3, 1, 0);
    assert(video_force_key[0] && video_force_key[1] && !video_force_key[2]);
    assert(audio_before_video[0] == 1 && audio_before_video[1] > audio_before_video[0]);
    assert(video_stamp >= 1600);

    run(1, twice, 2, 0, 0, 2, 0, -ETIMEDOUT);
    run(0, recovery, 3, 0, 0, 1, 0, -ETIMEDOUT);
    run(1, running, 2, 0, 0, 2, 1, -ETIMEDOUT);
    run(1, hard_failure, 1, 0, 0, 1, 0, -EIO);
    run(1, recovery, 3, -ETIMEDOUT, 0, 0, 0, -ETIMEDOUT);
    run(1, recovery, 3, 0, 1, 1, 0, 0);
    return 0;
}
''', include_dirs=[CORE], libraries=["pthread"], sources=[CORE / "stream_media_timeline.c"])


if __name__ == "__main__":
    unittest.main()
