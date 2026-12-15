"""Replay AI callbacks through the RK control poll and the common end policy."""
import re
import unittest

from test_s3_product_regressions import ROOT, function, run_c

APP = ROOT / "firmware/rk/rv1106/luckfox-pico-ultra-w"


class Rv1106AiEndDrainTest(unittest.TestCase):
    def replay(self, scenario):
        ai = (APP / "vendor/device-core/src/tirtc_ai.c").read_text(encoding="utf-8")
        media = (APP / "src/rv1106_media.c").read_text(encoding="utf-8")
        state = ai[ai.index("#define AI_CONNECT_TIMEOUT_MS"):ai.index("/* Active AI business")]
        event = re.search(r"typedef struct\s*\{[^{}]*\}\s*AiDisconnectEvent;", ai).group()
        helpers = [function(ai, name) for name in (
            "_ai_start_audio_clear_locked", "_ai_start_audio_enqueue_locked",
            "_ai_start_audio_temporary", "_ai_start_audio_check_locked",
            "_ai_start_audio_drain_locked", "_ai_start_audio_drain",
            "_ai_stop_owned", "ai_stop_session", "ai_is_active")]
        # Include the adapter's actual drain functions when replaying a fixed tree.
        for name in ("_ai_begin_end_locked", "_ai_poll_end"):
            if name in ai:
                helpers.append(function(ai, name))
        methods = [function(ai, name) for name in (
            "_ai_queue_terminal", "_a_on_conn_error", "_a_on_disconnected", "_a_on_audio",
            "_a_on_command", "_ai_handle_message", "ai_poll")]
        status = function(media, "playback_ai_drained") if "playback_ai_drained" in media else ""
        run_c(r'''
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "cJSON.h"
#include "xiaotai_ai_protocol.h"

typedef enum { SESS_IDLE, SESS_CONNECTING, SESS_IN_CALL, SESS_DISCONNECTING } SessionState;
enum { TIRTC_E_CONN_REMOTECLOSE=-2, DEVICE_BUSINESS_AI=3, STREAM_ID_AI=1, CMD_AI=0x2100, SDK_CALLBACK_COPY_CAPACITY=1024 };
typedef void *tirtc_conn_t;
typedef struct { unsigned stream_id, media, flags, ts, length; } TIRTCFRAMEINFO;
typedef struct { unsigned media, flags; } AudioFormat;
typedef struct { int segment, final; } Group;
typedef struct { Group group[2]; } DeviceAiCaptionState;
typedef struct { uint64_t media_generation; unsigned audio_pts, has_audio_pts, segment, is_final; } DeviceObservedAiCaption;
typedef struct { char id_json[16]; uint64_t generation; } AiCallRequest;
typedef struct AiState AiState;
typedef void (*ai_session_end_cb)(void *);
''' + state + event + r'''
#include <stdatomic.h>
static struct { pthread_mutex_t queue_lock; int count, business; uint64_t generation; }
    g={.queue_lock=PTHREAD_MUTEX_INITIALIZER,.business=DEVICE_BUSINESS_AI};
static struct { int playback_block; } hub;
''' + status + r'''
#define LOG_W(...) ((void)0)
#define LOG_I(...) ((void)0)
#define LOG_E(...) ((void)0)
#define LOG_D(...) ((void)0)
#define STR_COPY(dst,src) strcpy(dst,src)
#define device_protocol_parse(json,n) cJSON_Parse(json)
#define device_protocol_rpc(msg) 1
#define device_protocol_start_reply(...) 0
#define device_protocol_caption(...) 0
#define device_protocol_call_request(...) ((const char *)0)
#define device_protocol_id(...) 0
#define device_observe_ai_text(...) ((void)0)
#define device_observe_ai_caption(who,text,caption) ((void)(caption),(void)(text))
#define device_observe_ai_transcript(...) ((void)0)
#define device_observe_ai_vision(...) ((void)0)
#define _ai_same_tool(...) 0
#define _ai_flush(...) 0
#define _ai_reply(...) ((void)0)
#define _ai_send_deferred_start(...) ((void)0)
#define sdk_callback_enter(...) ((void)0)
#define sdk_callback_leave(...) ((void)0)
#define device_media_ai_drained playback_ai_drained
static int g_stop, frames, flushes, sends, disconnects, rounds, busy, ended;
static int64_t clock_ms;
static AiState state={.lock=PTHREAD_MUTEX_INITIALIZER,.close_lock=PTHREAD_MUTEX_INITIALIZER};
static AiState *_active_ai(void) { return &state; }
static int64_t now_ms(void) { return clock_ms; }
static uint64_t device_adapter_session_generation(int b) { return g.generation; }
static void device_media_ai_round(uint64_t generation, int last) {
    assert(generation==g.generation && last); ++rounds;
}
static void _ai_schedule_terminal(const AiDisconnectEvent *e) { /* poll fallback */ }
static void *_ai_push_thread(void *arg) { assert(0); return NULL; }
static int _ai_submit_audio_locked(const TIRTCFRAMEINFO *f, const void *data) {
    if(busy) return -EAGAIN;
    ++frames; ++g.count; hub.playback_block=1; return 0;
}
static void device_media_sink_flush(int b,uint64_t generation) {
    ++flushes; g.count=hub.playback_block=0;
}
static void TiRtcDisconnect(void *h) { ++disconnects; }
static void TiRtcSendCommand(void *h, int cmd,const char *json,uint32_t len) { ++sends; }
static void finished(void *arg) { ++ended; }
''' + '\n'.join(helpers + methods) + r'''
static void begin(void) {
    static AudioFormat format={.media=7};
    state.active=state.push_running=state.video_running=1;
    state.session_state=SESS_IN_CALL;
    state.rx_blocked=0;
    state.hconn=&state;
    state.down_audio_format=&format;
    state.on_session_end=finished;
    strcpy(state.session_id,"live");
    ++state.connect_generation;
    state.media_generation=++g.generation;
}
static void end_command(void) {
    const char msg[]="{\"jsonrpc\":\"2.0\",\"method\":\"end_session\",\"params\":{\"session_id\":\"live\"}}";
    _a_on_command(state.hconn,CMD_AI,msg,sizeof(msg)-1);
}
static void packet(void) {
    TIRTCFRAMEINFO frame={.stream_id=1,.media=7,.length=1};
    unsigned char data=1;
    _a_on_audio(&state,&frame,&data);
}
static void poll_at(int64_t ms) { clock_ms=ms; ai_poll(&state); }
int main(void) {
    begin();
''' + scenario + r'''
}
''', include_dirs=(ROOT / "product/include", "/usr/include/cjson"),
              sources=(ROOT / "product/src/xiaotai_ai_protocol.c",), libraries=("cjson", "pthread"))

    def test_end_signal_keeps_late_frames_and_last_hardware_write(self):
        self.replay("""
    end_command(); poll_at(100);
    assert(ai_is_active(&state) && !state.push_running && !state.video_running && rounds==1);
    poll_at(1599); assert(!flushes);
    packet(); assert(frames==1);
    poll_at(1600); assert(!flushes);
    g.count=0; poll_at(1800); assert(!flushes); /* AO still busy */
    hub.playback_block=0; poll_at(1900);
    assert(!ai_is_active(&state) && ended==1 && disconnects==1);
""")

    def test_transport_before_poll_drains_prefix_without_double_disconnect(self):
        self.replay("""
    state.startup_audio_gate=1; state.startup_audio_generation=state.connect_generation;
    busy=1; packet(); end_command(); _a_on_disconnected(&state);
    busy=0; poll_at(100); packet();
    assert(ai_is_active(&state) && frames==1 && !flushes && !state.push_running);
    g.count=hub.playback_block=0; poll_at(200);
    assert(ended==1 && !disconnects && !sends);
""")

    def test_repeated_end_cannot_extend_timeout_or_end_a_new_session(self):
        self.replay("""
    packet(); end_command(); poll_at(100);
    end_command(); poll_at(4900); assert(!flushes);
    poll_at(5100); assert(ended==1 && disconnects==1);
    begin(); packet(); poll_at(12000);
    assert(ai_is_active(&state) && state.push_running && frames==2 && ended==1);
    end_command(); poll_at(13000); ai_stop_session(&state);
    assert(!ai_is_active(&state) && ended==2);
""")

    def test_transport_only_close_times_out_in_three_seconds(self):
        self.replay("""
    packet(); _a_on_disconnected(&state); poll_at(100);
    poll_at(2999); assert(!flushes);
    poll_at(3000); assert(ended==1 && !disconnects && !sends);
""")

    def test_close_after_end_and_reused_handle_keep_the_new_session_isolated(self):
        self.replay("""
    packet(); end_command(); poll_at(100);
    _a_on_disconnected(&state); poll_at(200); assert(!flushes);
    g.count=hub.playback_block=0; poll_at(1600);
    assert(ended==1 && !disconnects && !sends);
    begin(); strcpy(state.session_id,"new");
    end_command(); poll_at(1800); packet(); poll_at(7300);
    assert(ai_is_active(&state) && state.push_running && frames==2 && ended==1);
    ai_stop_session(&state);
    assert(ended==2 && disconnects==1 && sends==1);
""")

    def test_unexpected_failure_closes_immediately_but_remote_close_preserves_audio(self):
        self.replay("""
    packet(); _a_on_conn_error(&state,-1); poll_at(100);
    assert(ended==1 && disconnects==1 && !sends);
    begin(); packet(); _a_on_conn_error(&state,TIRTC_E_CONN_REMOTECLOSE); poll_at(200);
    assert(ended==1 && ai_is_active(&state));
    _a_on_disconnected(&state); g.count=hub.playback_block=0;
    poll_at(400); assert(ended==2 && disconnects==1 && !sends);
""")
