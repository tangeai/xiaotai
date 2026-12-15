"""Replay the RV1106 WeChat answer deadline and verify its alarm-only wiring."""
import re
import unittest

from test_s3_product_regressions import ROOT, function, run_c


CORE = ROOT / "firmware/rk/rv1106/luckfox-pico-ultra-w/vendor/device-core/src"


class AlarmVoipWindowTest(unittest.TestCase):
    def test_contact_refresh_does_not_restore_stale_authorization(self):
        voip = (CORE / "tirtc_voip.c").read_text(encoding="utf-8")
        main = (CORE / "main.c").read_text(encoding="utf-8")
        manual = function(main, "_handle_command").split('if (strcmp(command,"wxcontacts")==0) {', 1)[1].split("}", 1)[0]
        run_c(r'''
#include <assert.h>
#include <pthread.h>
#include <unistd.h>
#define LOG_D(...)
#define LOG_W(...)
typedef int cJSON;
typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t callers_refresh_cond;
    int callers_refresh_requested, callers_refresh_running, callers_refresh_stop;
    const char *voip_server, *mqtt_token;
} VoipState;
typedef struct { VoipState *voip; const char *voip_server, *mqtt_token; } DeviceRuntime;
static VoipState state={.lock=PTHREAD_MUTEX_INITIALIZER, .callers_refresh_cond=PTHREAD_COND_INITIALIZER};
static int requested, release, applied;
static cJSON lists[]={1,2};
static int voip_refresh_contacts(const char *s,const char *t,cJSON **out) {
    pthread_mutex_lock(&state.lock);
    int i=requested++;
    assert(i<2);
    pthread_cond_broadcast(&state.callers_refresh_cond);
    while(!i && !release) pthread_cond_wait(&state.callers_refresh_cond,&state.lock);
    pthread_mutex_unlock(&state.lock);
    *out=&lists[i]; return 0;
}
static void voip_set_auth_list(VoipState *vs,cJSON *list) {
    pthread_mutex_lock(&vs->lock); applied=*list; pthread_mutex_unlock(&vs->lock);
}
static void cJSON_Delete(cJSON *list) { (void)list; }
static int voip_list_authorized(VoipState *vs) { return 0; }
''' + function(voip, "voip_refresh_callers_worker") + function(voip, "voip_on_callers_update") + \
            function(main, "_mqtt_voip_callers") + r'''
static void refresh(DeviceRuntime *rt) {
''' + manual + r'''
}
int main(void) {
    alarm(5);
    DeviceRuntime rt={.voip=&state};
    pthread_t tid;
    assert(!pthread_create(&tid,NULL,voip_refresh_callers_worker,&state));
    _mqtt_voip_callers(&rt);
    pthread_mutex_lock(&state.lock);
    while(!requested) pthread_cond_wait(&state.callers_refresh_cond,&state.lock);
    pthread_mutex_unlock(&state.lock);
    refresh(&rt); /* the previously requested response is still in flight */
    pthread_mutex_lock(&state.lock);
    release=1;
    pthread_cond_broadcast(&state.callers_refresh_cond);
    while(state.callers_refresh_requested || state.callers_refresh_running)
        pthread_cond_wait(&state.callers_refresh_cond,&state.lock);
    assert(requested==2 && applied==2);
    state.callers_refresh_stop=1; pthread_cond_signal(&state.callers_refresh_cond);
    pthread_mutex_unlock(&state.lock);
    assert(!pthread_join(tid,NULL));
}
''', cflags=("-pthread",))

    def test_busy_rejections_drain_before_sdk_stop(self):
        voip = (CORE / "tirtc_voip.c").read_text(encoding="utf-8")
        main = (CORE / "main.c").read_text(encoding="utf-8")
        capacity = re.search(r"^#define VOIP_REJECT_QUEUE_CAPACITY\s+\d+", voip, re.M).group()
        fields = voip[voip.index("pthread_mutex_t reject_lock;"):voip.index("/* SDK session */")]
        worker = function(voip, "_voip_reject_worker")
        push = function(voip, "voip_reject_incoming_payload_async")
        stop = function(voip, "voip_stop_reject_worker")
        teardown = main.rsplit("session_arbiter_shutdown(&rt.arbiter);", 1)[1].split("voip_destroy(rt.voip);", 1)[0]
        run_c(r'''
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>
#define LOG_W(...) ((void)0)
#define STR_COPY(dst,src) snprintf(dst,sizeof(dst),"%s",src)
typedef int cJSON;
static const char *json_string_or_empty(const cJSON *p,const char *key) { return "valid"; }
''' + capacity + "\ntypedef struct {\n" + fields + r'''
} VoipState;
static VoipState state = {.reject_lock=PTHREAD_MUTEX_INITIALIZER,.reject_ready=PTHREAD_COND_INITIALIZER,
                          .reject_idle=PTHREAD_COND_INITIALIZER};
typedef struct { VoipState *voip; } DeviceRuntime;
static int dispatched;
static int voip_reject_session(const char *app, const char *model, const char *token,
                                const char *room, const char *payload, int reason) {
    /* Keep the first rejection in flight until the shutdown fence closes. */
    pthread_mutex_lock(&state.reject_lock);
    while (!state.reject_stop) pthread_cond_wait(&state.reject_ready, &state.reject_lock);
    pthread_mutex_unlock(&state.reject_lock);
    assert(reason == 5 + dispatched++);
    return 0;
}
''' + worker + "\n" + push + "\n" + stop + r'''
static void tirtc_runtime_stop(void) {
    assert(!state.reject_thread_started && dispatched == 2);
    assert(voip_reject_incoming_payload_async(&state,&(cJSON){0},7)<0);
}
static void stop_runtime(DeviceRuntime rt) {
''' + teardown + r'''
}
int main(void) {
    alarm(5);
    assert(!pthread_create(&state.reject_thread,NULL,_voip_reject_worker,&state));
    state.reject_thread_started=1;
    assert(!voip_reject_incoming_payload_async(&state,&(cJSON){0},5));
    assert(!voip_reject_incoming_payload_async(&state,&(cJSON){0},6));
    stop_runtime((DeviceRuntime){&state});
    voip_stop_reject_worker(&state); /* destroy after the normal shutdown */
    assert(!state.reject_count && dispatched==2);
    assert(!pthread_cond_destroy(&state.reject_idle));
    assert(!pthread_cond_destroy(&state.reject_ready));
    assert(!pthread_mutex_destroy(&state.reject_lock));
}
''', cflags=("-pthread",))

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
        self.assertIn("connect_outgoing_room", room)
        room = function(voip, "connect_outgoing_room")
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
        self.assertLess(room.index("if (ignored || ignored_alarm)"), room.index("if (local_sender)"))
        self.assertIn("retire_active_alarm_locked(vs)", function(voip, "_voip_stop_locked"))
        run_c(r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define STR_COPY(field, value) snprintf(field, sizeof(field), "%s", value)
typedef struct {
    int64_t ignored_call_until_ms, retired_alarm_until_ms;
    char active_alarm_call_id[64], ignored_call_id[64], retired_alarm_call_id[64], outgoing_call_id[64];
    int active_alarm, outgoing_alarm;
} VoipState;
static int64_t now_ms(void) { return 42000; }
''' + '\n'.join(function(voip, name) for name in (
    "remember_alarm_dial_locked", "remember_cancelled_dial_locked", "retire_active_alarm_locked")) + r'''
int main(void)
{
    VoipState vs = {.ignored_call_id="older", .ignored_call_until_ms=88000};
    retire_active_alarm_locked(&vs);
    assert(!strcmp(vs.ignored_call_id,"older"));
    assert(vs.ignored_call_until_ms == 88000);
    STR_COPY(vs.active_alarm_call_id, "this-alarm");
    vs.active_alarm = 1;
    retire_active_alarm_locked(&vs);
    assert(!strcmp(vs.ignored_call_id,"older"));
    assert(vs.ignored_call_until_ms == 88000);
    assert(!strcmp(vs.retired_alarm_call_id,"this-alarm") && vs.retired_alarm_until_ms == 102000);
    assert(!vs.active_alarm && !vs.active_alarm_call_id[0]);
    vs.outgoing_alarm = 1;
    STR_COPY(vs.outgoing_call_id, "cancelled");
    remember_cancelled_dial_locked(&vs);
    assert(!strcmp(vs.retired_alarm_call_id,"cancelled"));
    assert(!strcmp(vs.ignored_call_id,"older"));
    assert(vs.ignored_call_until_ms == 88000);
    return 0;
}
''')

    def test_alarm_ringback_matches_recipient_and_local_call(self):
        voip = (CORE / "tirtc_voip.c").read_text(encoding="utf-8")
        names = ("remember_early_room_locked", "_voip_alarm_ringback_matches_locked",
                 "clear_outgoing_locked", "remember_alarm_dial_locked",
                 "retire_active_alarm_locked", "remember_cancelled_dial_locked",
                 "outgoing_room_cancelled_locked", "connect_outgoing_room", "voip_on_call_incoming",
                 "voip_on_call_cancel", "voip_has_pending")
        code = [function(voip, name) for name in names]
        code.append(function((CORE / "main.c").read_text(encoding="utf-8"), "_mqtt_voip_cancel"))
        run_c(r'''
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define VOIP_OUTGOING_TIMEOUT_MS 30000
#include <string.h>

#define STR_COPY(dst, src) snprintf(dst, sizeof(dst), "%s", src)
#define LOG_D(...) ((void)0)
#define LOG_I(...) do { if (0) fprintf(stderr, __VA_ARGS__); } while (0)
#define LOG_W(...) ((void)0)
#define C_YELLOW ""
#define C_RESET ""

enum { SESS_CONNECTING = 1, SESS_IN_CALL, SESS_DISCONNECTING };
typedef struct cJSON {
    const char *id, *room, *openid, *sender;
    int type, valueint;
    const char *valuestring;
} cJSON;
typedef void (*voip_session_end_cb)(void *);
typedef struct { char call_id[64], room_id[128], peer_id[1024], token[1024]; } EarlyRingback;
typedef struct {
    char voip_server[96], mqtt_token[64], outgoing_alarm_ticket[64];
    EarlyRingback early_rooms[4];
    char cancelled_rooms[8][128];
    size_t cancelled_room_count;
    pthread_mutex_t lock, control_lock;
    uint64_t connect_generation, incoming_generation, pending_generation;
    uint64_t active_dial_generation;
    int64_t outgoing_deadline_ms, ignored_call_until_ms, pending_deadline_ms, retired_alarm_until_ms;
    int service_active, session_state, outgoing_call, outgoing_with_video, outgoing_alarm;
    int pending_call, pending_with_video, active_hconn_set, connect_pending, session_with_video;
    int active_alarm;
    const void *up_video_format;
    char device_id[64], active_room_id[128], active_alarm_call_id[64], ignored_call_id[64];
    char retired_alarm_call_id[64];
    char outgoing_openid[64], outgoing_call_id[64], voip_video[24], voip_audio[24];
    char pending_peer_id[24], pending_token[24], pending_room_id[24], pending_openid[64];
    char pending_app_id[24], pending_model_id[24], pending_session_token[24], pending_payload[24];
    voip_session_end_cb on_session_end;
    void *on_session_end_user;
} VoipState;

static int armed = 1;
static int ring_allowed(const char *openid, const char *ticket)
{ return armed && !strcmp(openid, "authorized") && !strcmp(ticket, "7"); }
static int (*device_product_vision_alarm_ring_allowed)(const char *, const char *) = ring_allowed;
static int calls, rejects, ends;
static int64_t clock_ms, connected_deadline;
static char connected_call[64];
static VoipState *receiving_receipt;
static VoipState *cancel_before_connect;

static int _voip_stop_locked(VoipState *vs, void *handle, uint64_t generation, int mode)
{ (void)vs; (void)handle; (void)generation; (void)mode; assert(!"unexpected active call stop"); return 0; }
typedef struct { VoipState *voip; int arbiter; } DeviceRuntime;
enum { SESSION_VOIP = 1 };
static void _mqtt_voip_cancel(void *ctx, const cJSON *p);
static const char *_payload_string(const cJSON *p, const char *key)
{ assert(!strcmp(key, "wx_room_id")); return p->room; }
static int session_arbiter_cancel_id(int *arbiter, int kind, const char *room_id)
{ assert(arbiter && kind == SESSION_VOIP && room_id[0]); return 0; }
static void _finish_kind(DeviceRuntime *rt, int kind)
{ (void)rt; (void)kind; assert(!"unexpected arbiter finish"); }
static void session_ended(void *unused) { (void)unused; ++ends; }

static void remote_cancel(VoipState *vs, const char *room_id)
{
    DeviceRuntime rt = {.voip=vs};
    _mqtt_voip_cancel(&rt, &(cJSON){.room=room_id});
}

static int64_t now_ms(void) { return clock_ms; }

static const char *json_string_or_empty(const cJSON *message, const char *key)
{
    if (!strcmp(key, "wx_call_id")) return message->id;
    if (!strcmp(key, "wx_room_id")) return message->room;
    if (!strcmp(key, "wx_user_openid")) return message->openid;
    if (!strcmp(key, "wx_from")) return message->sender;
    return "value";
}

static void voip_incoming_remark(VoipState *vs, const cJSON *payload, const char *openid,
                                 char *out, size_t length)
{ (void)vs; (void)payload; (void)openid; assert(length); out[0] = 0; }

static int voip_reject_incoming_payload_async(VoipState *vs, const cJSON *payload, int reason)
{ assert(vs && payload && (reason == 5 || reason == 7)); ++rejects; return 0; }

static int voip_start_session_locked(VoipState *vs, const char *peer, const char *token,
                                     const char *audio, int64_t deadline, const char *call_id)
{
    assert(vs->session_with_video && *peer && *token && *audio);
    ++calls;
    connected_deadline = deadline;
    STR_COPY(connected_call, call_id ? call_id : "");
    return 0;
}

static int lock_after_receipt(pthread_mutex_t *lock)
{
    if (cancel_before_connect && lock == &cancel_before_connect->control_lock) {
        VoipState *vs = cancel_before_connect;
        cancel_before_connect = NULL;
        remote_cancel(vs, "wx-room");
    }
    if (receiving_receipt && lock == &receiving_receipt->control_lock) {
        /* Model the HTTP thread recording its receipt just before re-check. */
        assert(!pthread_mutex_lock(&receiving_receipt->lock));
        STR_COPY(receiving_receipt->outgoing_call_id, "different-receipt");
        assert(!pthread_mutex_unlock(&receiving_receipt->lock));
        receiving_receipt = NULL;
    }
    return pthread_mutex_lock(lock);
}
#define pthread_mutex_lock lock_after_receipt
''' + '\n'.join(code) + r'''

enum { REJECT, ALLOW, STAGE, RECEIPT_CHANGED, DISARMED };
static void check(int alarm, const char *expected_id, cJSON message, int64_t now, int outcome)
{
    static const int format;
    VoipState vs = {.lock=PTHREAD_MUTEX_INITIALIZER, .control_lock=PTHREAD_MUTEX_INITIALIZER,
                    .connect_generation=7, .service_active=1, .outgoing_call=1,
                    .outgoing_with_video=1, .outgoing_alarm=alarm, .outgoing_deadline_ms=40000,
                    .outgoing_alarm_ticket="7", .outgoing_openid="authorized", .device_id="unit-1", .voip_video="camera",
                    .voip_audio="microphone", .up_video_format=&format};
    STR_COPY(vs.outgoing_call_id, expected_id);
    calls = rejects = 0;
    clock_ms = now;
    if (outcome == RECEIPT_CHANGED) receiving_receipt = &vs;
    armed = outcome != DISARMED;
    voip_on_call_incoming(&vs, &message);
    armed = 1;
    assert(!receiving_receipt);
    if (outcome == ALLOW) {
        assert(calls == 1 && rejects == 0 && !vs.outgoing_call);
        assert(connected_deadline == (alarm ? 40000 : 0));
        assert(!strcmp(connected_call, alarm ? message.id : ""));
        if (alarm) assert(vs.active_dial_generation == 7);
    } else {
        assert(calls == 0 && rejects == (outcome == REJECT));
        assert(vs.outgoing_call && !vs.active_room_id[0]);
        assert((vs.early_rooms[0].call_id[0] != 0) == (outcome == STAGE));
    }
    pthread_mutex_destroy(&vs.lock);
    pthread_mutex_destroy(&vs.control_lock);
}

static void ringback_cases(void)
{
    char max_id[64], oversized_id[65], oversized_room[129];
    memset(max_id, 'a', sizeof(max_id) - 1);
    memset(oversized_id, 'a', sizeof(oversized_id) - 1);
    memset(oversized_room, 'a', sizeof(oversized_room) - 1);
    max_id[sizeof(max_id) - 1] = oversized_id[sizeof(oversized_id) - 1] =
        oversized_room[sizeof(oversized_room) - 1] = 0;
    check(1, "", (cJSON){max_id, "room", "authorized", "unit-1"}, 13000, STAGE);
    check(1, "", (cJSON){oversized_id, "room", "authorized", "unit-1"}, 13000, REJECT);
    check(1, "", (cJSON){"id", oversized_room, "authorized", "unit-1"}, 13000, REJECT);
    check(1, "", (cJSON){"", "foreign-room", "authorized", "miniapp"}, 13000, REJECT);
    check(1, "", (cJSON){"", "foreign-room", "", ""}, 13000, REJECT);
    check(1, "", (cJSON){"id", "room", "authorized", ""}, 13000, REJECT);
    check(1, "", (cJSON){"id", "", "authorized", "device"}, 13000, REJECT);
    check(1, "", (cJSON){"id", "room", "other", "unit-1"}, 13000, REJECT);
    check(1, "", (cJSON){"id", "room", "authorized", "unit-1"}, 40000, REJECT);
    check(1, "", (cJSON){"id", "room", "authorized", "unit-1"}, 39999, STAGE);
    check(1, "", (cJSON){"id", "room", "authorized", "device"}, 13000, STAGE);
    check(1, "id", (cJSON){"id", "room", "authorized", "device"}, 13000, RECEIPT_CHANGED);
    check(1, "id", (cJSON){"id", "room", "authorized", "device"}, 13000, DISARMED);
    check(1, "id", (cJSON){"id", "room", "authorized", ""}, 13000, ALLOW);
    check(1, "id", (cJSON){"mismatch", "room", "authorized", "unit-1"}, 13000, REJECT);
    check(1, "id", (cJSON){"id", "room", "authorized", "miniapp"}, 13000, REJECT);
    check(1, "id", (cJSON){"id", "room", "", "device"}, 13000, REJECT);
    check(0, "", (cJSON){"", "room", "authorized", ""}, 13000, REJECT);
    check(0, "id", (cJSON){"", "room", "authorized", "device"}, 13000, REJECT);
    check(0, "id", (cJSON){"other-id", "room", "authorized", "device"}, 13000, REJECT);
    check(0, "id", (cJSON){"id", "room", "authorized", "miniapp"}, 13000, REJECT);
    check(0, "id", (cJSON){"id", "room", "", ""}, 13000, ALLOW);

    VoipState vs = {.lock=PTHREAD_MUTEX_INITIALIZER, .control_lock=PTHREAD_MUTEX_INITIALIZER,
                    .service_active=1, .device_id="unit-1", .ignored_call_id="manual",
                    .ignored_call_until_ms=30000, .active_alarm=1, .active_alarm_call_id="alarm"};
    calls = rejects = 0;
    retire_active_alarm_locked(&vs);
    voip_on_call_incoming(&vs, &(cJSON){"manual", "manual-room", "authorized", "unit-1"});
    assert(!calls && rejects == 1);
    voip_on_call_incoming(&vs, &(cJSON){"alarm", "alarm-room", "authorized", "unit-1"});
    assert(!calls && rejects == 2);
    voip_on_call_incoming(&vs, &(cJSON){"different-receipt", "invalid-room", "authorized", "unit-1"});
    assert(!calls && rejects == 3 && !vs.pending_call);
    voip_on_call_incoming(&vs, &(cJSON){"unknown", "late", "authorized", "device"});
    assert(!calls && rejects == 4 && !vs.pending_call);
    voip_on_call_incoming(&vs, &(cJSON){"inbound", "real", "authorized", "miniapp"});
    assert(!calls && rejects == 4 && vs.pending_call);
    pthread_mutex_destroy(&vs.lock);
    pthread_mutex_destroy(&vs.control_lock);
}

enum { EXACT, OLD_FIRST, OLD_LAST, EXPIRED, DISARM, CANCEL, NO_ID, HTTP_LOST, NEW_DIAL,
       MANUAL_CANCEL, MANUAL, EMPTY_ID, OVERSIZED_ID, NON_STRING_ID,
       RESTART_OLD_BEFORE, RESTART_OLD_AFTER, RESTART_MATCHED_BEFORE, RESTART_MATCHED_AFTER,
       CANCEL_STAGED, CANCEL_BEFORE_RINGBACK, CANCEL_AT_HANDOFF, CANCEL_AFTER_RECEIPT,
       CANCEL_OTHER_ROOM, CANCEL_TOO_MANY };
static int scenario;
static VoipState *state;
static cJSON user = {.type=1,.valuestring="authorized"}, root, data, caller, field = {.type=1,.valuestring="field"};
static cJSON receipt = {.type=1,.valuestring="new-id"}, code = {.type=2,.valueint=0};
static cJSON empty_receipt = {.type=1,.valuestring=""};
static cJSON oversized_receipt = {
    .type=1,.valuestring="abcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcd"
};
static int cJSON_IsString(const cJSON *node) { return node && node->type == 1; }
static int cJSON_IsNumber(const cJSON *node) { return node && node->type == 2; }
static cJSON *cJSON_GetObjectItem(const cJSON *node, const char *key)
{
    if (node == &caller) return !strcmp(key,"wx_open_id") ? &user : &field;
    if (node == &root) return !strcmp(key,"code") ? &code : &data;
    if (node == &data && !strcmp(key,"call_id")) {
        if (scenario == NO_ID || scenario == RESTART_OLD_BEFORE || scenario == RESTART_OLD_AFTER)
            return NULL;
        if (scenario == EMPTY_ID) return &empty_receipt;
        if (scenario == OVERSIZED_ID) return &oversized_receipt;
        if (scenario == NON_STRING_ID) return &code;
        return &receipt;
    }
    return NULL;
}
static cJSON *cJSON_CreateObject(void) { return &data; }
static cJSON *cJSON_AddStringToObject(cJSON *obj, const char *key, const char *value)
{ (void)key; assert(value); return obj; }
static cJSON *cJSON_AddNumberToObject(cJSON *obj, const char *key, int value)
{ (void)key; (void)value; return obj; }
static char *cJSON_PrintUnformatted(cJSON *obj) { (void)obj; return calloc(1,1); }
static void cJSON_Delete(cJSON *obj) { (void)obj; }
static cJSON *cJSON_Parse(const char *input) { (void)input; return &root; }
static void voip_on_callers_update(VoipState *ptr) { (void)ptr; assert(!"unexpected auth refresh"); }


static void room(const char *id) {
    cJSON msg = {id, id, "authorized", "unit-1"};
    voip_on_call_incoming(state, &msg);
}
static int _http_post_auth(const char *url, const char *token, const char *json,
                           char *response, size_t capacity, long *http_code) {
    assert(url && token && json && response && capacity);
    *http_code = 200;
    if (scenario >= CANCEL_STAGED) {
        cJSON ring = {receipt.valuestring, "wx-room", "authorized", "unit-1"};
        if (scenario == CANCEL_BEFORE_RINGBACK) remote_cancel(state, ring.room);
        if (scenario != CANCEL_AFTER_RECEIPT) voip_on_call_incoming(state, &ring);
        if (scenario == CANCEL_STAGED) {
            remote_cancel(state, ring.room);
            voip_on_call_incoming(state, &ring); /* Duplicate delivery. */
        }
        if (scenario == CANCEL_OTHER_ROOM) {
            remote_cancel(state, "old-room");
            remote_cancel(state, "");
        }
        if (scenario == CANCEL_AT_HANDOFF) cancel_before_connect = state;
        if (scenario == CANCEL_TOO_MANY) {
            for (int i = 0; i < 20; ++i) {
                char room_id[16];
                snprintf(room_id, sizeof(room_id), "previous-%d", i);
                remote_cancel(state, room_id);
            }
        }
        return 0;
    }
    if (scenario == OLD_FIRST || scenario == HTTP_LOST || scenario == RESTART_OLD_BEFORE ||
        scenario == RESTART_MATCHED_BEFORE) room("old-id");
    if (scenario < RESTART_OLD_BEFORE || scenario == RESTART_MATCHED_BEFORE) room("new-id");
    if (scenario == OLD_LAST) room("old-id");
    assert(calls == 0); /* An early room alone cannot claim the call. */
    if (scenario == EXPIRED) clock_ms += VOIP_OUTGOING_TIMEOUT_MS;
    if (scenario == DISARM) armed = 0;
    if (scenario == CANCEL || scenario == NEW_DIAL || scenario == MANUAL_CANCEL) {
        clear_outgoing_locked(state);
        ++state->connect_generation;
        if (scenario == NEW_DIAL) {
            state->outgoing_call = state->outgoing_alarm = 1;
            STR_COPY(state->outgoing_alarm_ticket, "next-ticket");
            STR_COPY(state->outgoing_call_id, "next-id");
        }
    }
    return scenario == HTTP_LOST ? -EIO : 0;
}
''' + function(voip, "_voip_do_outgoing_call") + r'''
static void restart_cases(void)
{
    for (int replay = RESTART_OLD_BEFORE; replay <= RESTART_MATCHED_AFTER; ++replay) {
        /* The platform may still deliver old-id after the alarm POST times out.
         * End this runtime and build a new one with no prior process state. */
        VoipState previous = {.lock=PTHREAD_MUTEX_INITIALIZER, .control_lock=PTHREAD_MUTEX_INITIALIZER,
                              .service_active=1, .device_id="unit-1", .voip_audio="mic",
                              .voip_video="cam", .up_video_format="h264"};
        state = &previous;
        scenario = HTTP_LOST;
        calls = rejects = 0;
        clock_ms = 1000;
        armed = 1;
        assert(_voip_do_outgoing_call(state, &caller, "video", "7") < 0 && !calls);
        pthread_mutex_destroy(&previous.control_lock);
        pthread_mutex_destroy(&previous.lock);

        VoipState restarted = {.lock=PTHREAD_MUTEX_INITIALIZER, .control_lock=PTHREAD_MUTEX_INITIALIZER,
                               .service_active=1, .device_id="unit-1", .voip_audio="mic",
                               .voip_video="cam", .up_video_format="h264"};
        state = &restarted;
        scenario = replay;
        calls = rejects = 0;
        clock_ms = 0;
        int result = _voip_do_outgoing_call(state, &caller, "video", NULL);
        if (replay == RESTART_OLD_AFTER || replay == RESTART_MATCHED_AFTER) room("old-id");
        if (replay == RESTART_MATCHED_AFTER) room("new-id");
        if (replay == RESTART_OLD_BEFORE || replay == RESTART_OLD_AFTER) {
            assert(!calls && !restarted.pending_call && !restarted.outgoing_call && result < 0);
        } else {
            assert(!result && calls == 1 && !strcmp(restarted.active_room_id, "new-id"));
        }
        pthread_mutex_destroy(&restarted.control_lock);
        pthread_mutex_destroy(&restarted.lock);
    }
}

static void remote_cancel_cases(void)
{
    for (int alarm = 0; alarm <= 1; ++alarm) {
        for (scenario = CANCEL_STAGED; scenario <= CANCEL_TOO_MANY; ++scenario) {
            VoipState vs = {.lock=PTHREAD_MUTEX_INITIALIZER, .control_lock=PTHREAD_MUTEX_INITIALIZER,
                            .service_active=1, .device_id="unit-1", .voip_audio="mic",
                            .voip_video="cam", .up_video_format="h264", .on_session_end=session_ended};
            state = &vs;
            calls = rejects = ends = 0;
            armed = 1;
            clock_ms = 1000;
            int result = _voip_do_outgoing_call(state, &caller, "video", alarm ? "7" : NULL);
            if (scenario == CANCEL_AFTER_RECEIPT) {
                assert(!result && vs.outgoing_call && !calls);
                remote_cancel(state, "wx-room");
                voip_on_call_incoming(state, &(cJSON){"new-id", "wx-room", "authorized", "unit-1"});
            } else if (scenario != CANCEL_OTHER_ROOM) {
                assert(result < 0);
            }
            assert(!cancel_before_connect && !vs.outgoing_call);
            assert(calls == (scenario == CANCEL_OTHER_ROOM));
            assert(ends == (scenario != CANCEL_OTHER_ROOM));
            if (scenario == CANCEL_TOO_MANY) {
                /* A subsequent dial can use the same room name after the
                 * previous reservation has been released. */
                int old = scenario;
                scenario = CANCEL_OTHER_ROOM;
                receipt.valuestring = "next-id";
                assert(!_voip_do_outgoing_call(state, &caller, "video", alarm ? "7" : NULL));
                assert(calls == 1 && !strcmp(vs.active_room_id, "wx-room"));
                receipt.valuestring = "new-id";
                scenario = old;
            }
            pthread_mutex_destroy(&vs.control_lock);
            pthread_mutex_destroy(&vs.lock);
        }
    }
}

int main(void) {
    remote_cancel_cases();
    restart_cases();
    ringback_cases();
    for (scenario = EXACT; scenario <= NON_STRING_ID; ++scenario) {
        VoipState vs = {.lock=PTHREAD_MUTEX_INITIALIZER, .control_lock=PTHREAD_MUTEX_INITIALIZER,
                        .service_active=1, .device_id="unit-1", .voip_audio="mic",
                        .voip_video="cam", .up_video_format="h264"};
        state = &vs;
        clock_ms=1000; armed=1; calls=rejects=0;
        int result = _voip_do_outgoing_call(&vs, &caller, "video", scenario < MANUAL_CANCEL ? "7" : NULL);
        if (scenario <= OLD_LAST || scenario == MANUAL) {
            assert(result == 0 && calls == 1 && !strcmp(vs.active_room_id,"new-id"));
            assert(connected_deadline == (scenario >= MANUAL ? 0 : 31000));
            room("new-id");
            assert(calls == 1 && !rejects); /* Duplicate must not reject an established room. */
        } else {
            assert(result != 0 && !calls && !vs.pending_call);
            if (scenario == EXPIRED || scenario == DISARM || scenario == CANCEL || scenario == NEW_DIAL)
                assert(!strcmp(vs.retired_alarm_call_id,"new-id"));
            if (scenario == NEW_DIAL) {
                room("new-id");
                assert(!strcmp(vs.outgoing_call_id,"next-id") && !calls && vs.outgoing_call);
            } else {
                room("new-id");
                assert(!calls && !vs.outgoing_call && !vs.pending_call);
            }
        }
        pthread_mutex_destroy(&vs.control_lock);
        pthread_mutex_destroy(&vs.lock);
    }
    return 0;
}
''', libraries=["pthread"])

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
