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


if __name__ == "__main__":
    unittest.main()
