// SPDX-License-Identifier: MIT
/* Replay the real packet-audio owner and wire parser, without an RTC peer or a device. */
#undef NDEBUG
#include "live_session_internal.h"
#include "live_local_runtime.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    xiaotai_timer_fn_t fn;
    void *ctx;
    int64_t due;
    uint32_t id;
} wake_t;
static wake_t wake;
static int64_t now;
static uint64_t rtc = 50, biz = 20;
static unsigned closes, opens, seals, reads, stops, sends, pumps, flushes;
static bool reject_enqueue;
static bool silent, sealed, pending, no_timer;
static xiaotai_media_status_t progress_rc, input_rc;

int64_t __wrap_xiaotai_time_us(void) { return now; }

xiaotai_err_t __wrap_xiaotai_timer_start(uint32_t delay, xiaotai_timer_fn_t fn, void *ctx, uint32_t *id)
{
    static uint32_t serial;
    assert(!wake.fn && fn && delay);
    if (no_timer) return XIAOTAI_ERR_NO_MEM;
    *id = ++serial;
    wake = (wake_t){fn, ctx, now + delay * 1000LL, *id};
    return XIAOTAI_OK;
}

void __wrap_xiaotai_timer_cancel(uint32_t id)
{
    if (id && id == wake.id) wake = (wake_t){0};
}

/* An owner can dispatch late. Deadlines must not count callbacks. */
static void advance(unsigned ms)
{
    now += ms * 1000LL;
    if (wake.fn && wake.due <= now) {
        wake_t due = wake;
        wake = (wake_t){0};
        due.fn(due.ctx);
    }
}

static void check_owner(uint64_t g)
{
    assert(g == rtc);
    const bool acquired = live_lock_try_acquire();
    assert(acquired);
    live_lock_release();
}

static xiaotai_media_status_t inputs(uint64_t g, bool silence, xiaotai_media_camera_gate_t camera)
{
    check_owner(g);
    assert(camera == XIAOTAI_MEDIA_CAMERA_OFF);
    if (silence) ++closes;
    else ++opens;
    if (!input_rc) silent = silence;
    return input_rc;
}

static xiaotai_media_status_t progress(uint64_t g, bool end, bool *drained, uint64_t *completed)
{
    check_owner(g);
    ++reads;
    if (progress_rc) return progress_rc;
    if (end) { sealed = true; ++seals; }
    *completed = 88; /* unrelated prompt */
    *drained = sealed && !pending;
    return XIAOTAI_MEDIA_OK;
}

static xiaotai_media_status_t flush(uint64_t g)
{
    check_owner(g);
    ++flushes;
    return XIAOTAI_MEDIA_OK;
}

static xiaotai_media_status_t stop(uint64_t g, uint32_t drain)
{
    check_owner(g);
    assert(!drain);
    ++stops;
    return XIAOTAI_MEDIA_OK;
}

static xiaotai_err_t pump(uint64_t g, uint8_t audio, uint8_t video)
{
    check_owner(g);
    assert(audio && !video);
    assert(silent == (g_live_variant.opening_limit_ms != 0));
    ++pumps;
    return XIAOTAI_OK;
}

xiaotai_err_t __wrap_live_sess_enqueue_ai_io(const live_ai_io_op_t *op)
{
    if (op->kind == LIVE_AI_IO_TOOL_HANDOFF) {
        assert(op->rtc_gen == rtc && op->biz_gen == biz && silent);
        ++sends;
        if (!reject_enqueue) return XIAOTAI_OK;
        now += 1000;
        return XIAOTAI_ERR_BUSY;
    }
    assert(op->kind == LIVE_AI_IO_INTERRUPT && op->rtc_gen == rtc && !silent);
    ++sends;
    return XIAOTAI_OK;
}

static xiaotai_err_t unused_send(xiaotai_cloud_service_session *cs, uint64_t g, uint32_t word,
                                 const uint8_t *data, size_t size)
{
    (void)cs; (void)g; (void)word; (void)data; (void)size;
    assert(0);
    return XIAOTAI_FAIL;
}

/* Exercise both the public copy/post path and the real delayed owner job. */
static void (*queued)(void *);
static void *payload;
xiaotai_err_t __wrap_xiaotai_run(void (*job)(void *), void *ctx)
{
    assert(!queued);
    queued = job;
    payload = ctx;
    return XIAOTAI_OK;
}

static void dispatch(void)
{
    assert(queued);
    void (*job)(void *) = queued;
    queued = NULL;
    job(payload);
    payload = NULL;
}

static void post(uint64_t g, const char *json)
{
    xiaotai_cloud_service_rtc_command_event e = {.word = 0x2100, .generation = g};
    assert(strlen(json) < sizeof e.data);
    e.size = (uint16_t)strlen(json);
    memcpy(e.data, json, e.size);
    const xiaotai_err_t rc = xiaotai_live_feed_rtc_command(&e);
    assert(rc == XIAOTAI_OK);
}

static void receive(uint64_t g, const char *json)
{
    post(g, json);
    dispatch();
}

static void end(void) { receive(rtc, "{\"method\":\"round_end\"}"); }
static void begin(void) { receive(rtc, "{\"method\":\"round_start\"}"); }

static void start(unsigned limit, unsigned tail)
{
    assert(!wake.fn);
    ++rtc;
    ++biz;
    now += 10000000;
    closes = opens = reads = seals = stops = sends = pumps = flushes = 0;
    silent = sealed = pending = false;
    live_lock_acquire();
    g_live.registered = g_live.has_custom_media = true;
    g_live_variant.media_ops = (xiaotai_live_media_ops_t){
        .progress = progress, .set_inputs = inputs, .stop = stop, .flush_playback = flush,
    };
    g_live_variant.opening_limit_ms = limit;
    g_live_variant.opening_tail_ms = tail;
    g_live.pump_ops.start = pump;
    g_live.fg_rtc_gen = g_live.media_gen = rtc;
    live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_CONNECTING);
    live_view_set_ai_generation_locked(biz);
    const bool sent = ai_step(&g_live.ai.phase, AI_SEND);
    assert(sent);
    strcpy(g_live.ai.request_id, "1234");
    live_lock_release();
    receive(rtc, "{\"id\":\"1234\",\"result\":{\"session_id\":\"s\","
                 "\"input_audio\":{\"codec\":\"opus\",\"sample_rate\":16000,\"channels\":1},"
                 "\"output_audio\":{\"codec\":\"opus\",\"sample_rate\":16000,\"channels\":1}}}");
}

static void stop_ai(void)
{
    live_sess_ai_stop_action_owner(biz);
    assert(!wake.fn && stops == 1 && !g_live.media_gen);
}

static void late_packet(void)
{
    start(3000, 160);
    assert(closes == 1 && silent && pumps == 1);
    begin();
    pending = true;
    end();
    assert(sealed && !opens);
    advance(200);
    assert(silent && reads >= 2);
    pending = false;
    advance(20); /* first actual drain */
    advance(159);
    assert(!opens);
    sealed = false;
    pending = true; /* same round, no second END */
    advance(1);
    assert(!opens && sealed);
    pending = false;
    advance(20);
    advance(159);
    assert(!opens);
    advance(1); /* no second END, even after the late packet */
    assert(opens == 1 && !silent && !wake.fn);
    end();
    assert(opens == 1 && !wake.fn);
    stop_ai();
}

static void deadlines(void)
{
    start(0, 0);
    begin();
    end();
    advance(3000);
    assert(!closes && !opens && !reads && !wake.fn);
    stop_ai();
    start(3000, 160);
    receive(rtc - 1, "{\"method\":\"round_end\"}");
    advance(2999);
    const bool accepted = live_opening_owner(rtc, OPEN_ACCEPT); /* pump admission retry */
    assert(accepted);
    assert(closes == 1 && !reads && !opens && silent);
    advance(1);
    assert(opens == 1 && !silent);
    stop_ai();
    start(3000, 160);
    end();
    for (unsigned i = 0; i < 18; ++i) {
        advance(159);
        sealed = false; /* late packet already played between polls */
        advance(1);
        assert(!opens);
    }
    advance(119);
    assert(!opens);
    advance(1);
    assert(opens == 1);
    stop_ai();
    start(400, 25);
    begin();
    end();
    advance(24);
    wake_t previous = wake;
    begin(); /* not another packet of the ended burst */
    uint32_t id = wake.id;
    previous.fn(previous.ctx);
    assert(wake.id == id);
    advance(40);
    assert(!opens);
    end();
    advance(24);
    assert(!opens);
    end(); /* duplicate must not restart the tail */
    advance(1);
    assert(opens == 1);
    stop_ai();
}

static void cancellations(void)
{
    start(3000, 160);
    end();
    wake_t stale = wake;
    post(rtc, "{\"method\":\"round_end\"}");
    void (*old_job)(void *) = queued;
    void *old_payload = payload;
    queued = NULL;
    stop_ai();
    start(3000, 160);
    uint32_t id = wake.id;
    old_job(old_payload);
    stale.fn(stale.ctx);
    assert(wake.id == id);
    receive(rtc - 1, "{\"method\":\"interrupt\"}");
    live_sess_ai_interrupt_action_owner(biz - 1);
    assert(!reads && !opens && wake.fn);
    end();
    g_live.cloud_session = (void *)&rtc;
    g_live.cloud_ops.rtc_send_command = unused_send;
    live_sess_ai_interrupt_action_owner(biz);
    assert(opens == 1 && sends == 1 && !wake.fn);
    g_live.cloud_session = NULL;
    end();
    assert(!wake.fn);
    stop_ai();

    start(3000, 160);
    end();
    stale = wake;
    xiaotai_lease_event_t revoke = {.change = XIAOTAI_LEASE_RETURN_REQUESTED, .key = {.id = 2, .generation = 3}};
    g_live.fg_lease = (live_lease_t){.active = true, .key = revoke.key};
    live_session_on_lease_event(&(xiaotai_event_t){.data = &revoke, .size = sizeof revoke}, NULL);
    assert(!wake.fn && stops == 1 && !opens);
    start(3000, 160);
    stale.fn(stale.ctx);
    assert(silent && !opens && !reads);
    receive(rtc, "{\"method\":\"interrupt\"}");
    assert(!silent && !wake.fn);
    stop_ai();
}

static void remote_drain(xiaotai_media_status_t failure)
{
    start(3000, 160);
    pending = true;
    wake_t stale = wake;
    advance(2999);
    receive(rtc, "{\"method\":\"end_session\"}");
    const int64_t deadline = g_live.ai.drain_deadline;
    assert(deadline && sealed && silent);
    input_rc = failure;
    advance(1);
    stale.fn(stale.ctx);
    assert(silent && !opens && !stops && !wake.fn && !g_live_variant.opening.rtc);
    begin();
    end();
    receive(rtc, "{\"method\":\"interrupt\"}");
    receive(rtc, "{\"method\":\"end_session\"}");
    assert(!opens && !flushes && !stops && g_live.ai.drain_deadline == deadline);
    pending = false;
    live_local_finish_ai_owner();
    assert(stops == 1 && !opens && !wake.fn && !g_live.media_gen);
    input_rc = XIAOTAI_MEDIA_OK;
}

static xiaotai_err_t idle(xiaotai_cloud_service_session *cs, xiaotai_cloud_service_rtc_mode mode, uint64_t g)
{
    assert(cs == (void *)&rtc && g == rtc && mode == XIAOTAI_CLOUD_SERVICE_RTC_IDLE);
    return XIAOTAI_OK;
}

/* Exercise the existing shared tool route up to the I/O queue. No target
 * operation may run on rollback or after disconnect. */
static void handoff(bool reject)
{
    reject_enqueue = reject;
    g_live.cloud_session = (void *)&rtc;
    g_live.cloud_online = g_live.has_cloud_ops = true;
    g_live.online_gen = 1;
    g_live.cloud_ops = (xiaotai_live_cloud_ops_t){
        .room_join = xiaotai_cloud_service_room_join,
        .room_assignment = xiaotai_cloud_service_room_assignment,
        .room_connect = xiaotai_cloud_service_room_connect,
        .rtc_start = idle,
    };
    receive(rtc, "{\"jsonrpc\":\"2.0\",\"id\":\"tool\",\"method\":\"tools/call\","
                 "\"params\":{\"name\":\"join_room\",\"arguments\":{\"room_code\":\"007123\",\"password\":\"0912\"}}}");
    assert(sends == 1);
}

static void reply_done(bool failed)
{
    g_live.ai.handoff_reply_failed = failed;
    g_live.ai.reply = AI_READY;
    live_sess_ai_post_handoff_done_job_owner();
    dispatch();
}

static void finish_tool(void)
{
    g_live.cloud_online = g_live.has_cloud_ops = false;
    g_live.cloud_session = NULL;
    g_live.cloud_ops = (xiaotai_live_cloud_ops_t){0};
    if (g_live.media_gen) stop_ai();
}

static void expect_ai_state(uint8_t expected)
{
    live_lock_acquire();
    const uint8_t state = live_snap_locked()->ai.state;
    live_lock_release();
    assert(state == expected);
}

static void enqueue_failure(void)
{
    start(3000, 160);
    advance(2999);
    wake_t old = wake;
    handoff(true); /* enqueue returns BUSY at the original deadline */
    expect_ai_state(XIAOTAI_UI_SESSION_ACTIVE);
    assert(!silent && opens == 1 && !wake.fn);
    old.fn(old.ctx);
    assert(opens == 1);
    finish_tool();
}

static void handoff_wait(xiaotai_media_status_t failure, bool rollback)
{
    start(3000, 160);
    end();
    wake_t stale = wake;
    handoff(false);
    expect_ai_state(XIAOTAI_UI_SESSION_ENDING);
    assert(g_live.ai.transfer == AI_REPLY);
    input_rc = failure;
    advance(160);
    stale.fn(stale.ctx);
    assert(silent && !opens && !stops);
    end();
    receive(rtc, "{\"method\":\"interrupt\"}");
    advance(2840);
    assert(!opens && !flushes && !stops);
    input_rc = XIAOTAI_MEDIA_OK;
    if (!rollback) g_live.cloud_online = false;
    reply_done(rollback);
    stale.fn(stale.ctx);
    if (rollback) {
        expect_ai_state(XIAOTAI_UI_SESSION_ACTIVE);
        assert(opens == 1 && !silent && !stops && !wake.fn);
    } else {
        assert(stops == 1 && !opens && !wake.fn && !g_live.media_gen);
    }
    finish_tool();
}

static void rollback_before_limit(void)
{
    start(3000, 160);
    end();
    handoff(false);
    wake_t old = wake;
    advance(160); /* expiration is suppressed, then the burst acquires a late packet */
    sealed = false;
    pending = true;
    advance(2839);
    reply_done(true);
    assert(!opens && silent && sealed && wake.fn);
    const uint32_t rearmed = wake.id;
    old.fn(old.ctx);
    assert(wake.id == rearmed && !opens);
    advance(1);
    assert(opens == 1 && !silent && !wake.fn);
    finish_tool();
}

static void zero_tail(void)
{
    start(3000, 0);
    advance(1);
    assert(!opens && !reads);
    pending = true;
    end();
    assert(!opens && silent && sealed);
    pending = false;
    advance(20);
    assert(opens == 1 && !silent && !wake.fn);
    stop_ai();
}

static void failures(void)
{
    start(3000, 160);
    end();
    progress_rc = XIAOTAI_MEDIA_BUSY;
    advance(160);
    assert(!opens);
    progress_rc = XIAOTAI_MEDIA_IO;
    advance(2839);
    assert(!opens);
    advance(1);
    assert(opens == 1 && !silent);
    progress_rc = XIAOTAI_MEDIA_OK;
    stop_ai();

    /* A failed progress query cannot inherit the previous tail. */
    start(3000, 160);
    end();
    progress_rc = XIAOTAI_MEDIA_BUSY;
    advance(160);
    progress_rc = XIAOTAI_MEDIA_OK;
    advance(20);
    advance(159);
    assert(silent && !opens);
    advance(1);
    assert(!silent && opens == 1);
    stop_ai();

    input_rc = XIAOTAI_MEDIA_BUSY;
    start(3000, 160);
    assert(!pumps && stops == 1 && !wake.fn);
    input_rc = XIAOTAI_MEDIA_OK;
    start(3000, 160);
    input_rc = XIAOTAI_MEDIA_IO;
    advance(3000);
    assert(silent && opens == 1 && stops == 1 && !wake.fn);
    input_rc = XIAOTAI_MEDIA_OK;
    start(3000, 160);
    end();
    input_rc = XIAOTAI_MEDIA_BUSY;
    advance(160);
    assert(silent && opens == 1 && stops == 1 && !wake.fn);
    input_rc = XIAOTAI_MEDIA_OK;
    start(3000, 160);
    no_timer = true;
    end();
    assert(stops == 1 && !wake.fn && !opens);
    start(3000, 160);
    assert(!pumps && !wake.fn && stops == 1);
    no_timer = false;
}

int main(void)
{
    deadlines();
    late_packet();
    cancellations();
    failures();
    zero_tail();
    remote_drain(XIAOTAI_MEDIA_OK);
    remote_drain(XIAOTAI_MEDIA_BUSY);
    remote_drain(XIAOTAI_MEDIA_IO);
    enqueue_failure();
    handoff_wait(XIAOTAI_MEDIA_BUSY, true);
    handoff_wait(XIAOTAI_MEDIA_IO, false);
    rollback_before_limit();
    puts("opening silence: owner, sealed drain, late packet, deadlines and retirement passed");
    return 0;
}
