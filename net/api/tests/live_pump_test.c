// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
/* Host regression tests for L4a generation-scoped media frame pump
 * (net/api/src/live_pump.c + net/api/src/cloud_rtc.c):
 *   1. Single bind per generation on the business worker thread.
 *   2. Uplink (take -> uplink) gated strictly on CONNECTED + downlink (submit).
 *   3. stop(g) closes admission first and retries while BUSY until all
 *      in-flight downlink callbacks and uplink borrows have drained.
 *   4. Stale/zero generation rejection (INVALID_STATE / INVALID_ARG).
 *   5. RTC owner thread / drive callback protection (no self-pumping).
 *   6. Teardown order independence & task_create failure cleanup.
 *   7. Deterministic cross-generation double-stop ABA/TOCTOU isolation.
 *   8. Concurrent multi-round cross-generation stop/start stress. */
#include "xiaotai/net_api_live.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/cloud_service.h"
#include "xiaotai/cloud_media_bridge.h"
#include "xiaotai/media_frame.h"
#include "xiaotai/framework.h"
#include "xiaotai/rtc_tirtc.h"
#include "xiaotai/port/os.h"
#include "xiaotai_http_host.h"
#include "xiaotai_os_host.h"

#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

const xiaotai_board_ops_t *xiaotai_board_selected(void) { return NULL; }

typedef xiaotai_err_t (*expected_pump_get_fn)(xiaotai_live_pump_t *);
_Static_assert(_Generic(&xiaotai_net_live_pump_get, expected_pump_get_fn: 1, default: 0),
               "pump_get signature");

static xiaotai_live_pump_t s_pump;

#define CS(name) xiaotai_cloud_service_##name
#define RTC(name) XIAOTAI_CLOUD_SERVICE_RTC_##name

static xiaotai_signal_t s_rtc_ev_sig, s_sent_sig, s_submit_sig;
static xiaotai_signal_t s_hold_entered, s_hold_release;
static xiaotai_signal_t s_owner_check_done;
static xiaotai_signal_t s_aba_entered, s_aba_release;
static atomic_uint_least64_t s_aba_trap_gen;
static atomic_bool s_aba_armed;

static xiaotai_cloud_service_rtc_event s_events[128];
static atomic_uint s_ev_pub;
static unsigned s_ev_cons;
static xiaotai_cloud_service_session *s_relaunch_session;
static atomic_uint_least64_t s_relaunch_on_closed_gen;
static atomic_uint_least64_t s_relaunch_next_gen;
static atomic_int s_relaunch_result;
static xiaotai_signal_t s_relaunch_done;

static xiaotai_rtc_tirtc_config_t s_rtc_cfg;
static xiaotai_rtc_upcalls_t s_rtc_up;
static pthread_t s_business_thread;
static pthread_t s_owner_thread;
static atomic_bool s_owner_set;

/* Backend simulation state */
static atomic_bool s_accept_inbound;
static atomic_bool s_inject_down_audio;
static atomic_bool s_inject_down_video;
static atomic_uint s_down_audio_stream;
static atomic_uint s_down_video_stream;
static atomic_bool s_inject_remote_audio_sub;
static atomic_uint s_remote_audio_sub_stream;
static atomic_bool s_remote_audio_sub_on;
static xiaotai_signal_t s_remote_sub_done;
static atomic_bool s_run_owner_guard_check;
static atomic_bool s_run_on_frame_guard_check;
static atomic_uint s_owner_guard_gen;
static atomic_int s_owner_start_same_err;
static atomic_int s_owner_start_new_err;
static atomic_int s_owner_stop_err;
static atomic_int s_on_frame_start_err;
static atomic_int s_on_frame_stop_err;

static atomic_uint s_sent_audio;
static atomic_uint s_sent_video;
static atomic_uint s_last_sent_audio_stream;
static atomic_uint s_last_sent_video_stream;
static atomic_uint s_last_sent_audio_ts;
static atomic_uint s_last_sent_video_ts;
static atomic_bool s_last_sent_video_key;
static atomic_bool s_hold_video_send;
static xiaotai_signal_t s_video_send_entered, s_video_send_release;
static atomic_bool s_record_audio_fifo, s_supply_silence;
static atomic_uint s_fifo_count;
static uint32_t s_fifo_ts[32];
static int64_t s_send_us[32];
static atomic_bool s_block_audio, s_end_in_send;
static uint8_t s_fifo_byte[32];
static atomic_uint s_take_audio_burst_rem;
static atomic_uint s_take_audio_burst_seq;
static atomic_uint s_take_audio_again_cnt;
static atomic_uint s_sub_audio_calls;
static atomic_uint s_last_sub_audio_stream;
static atomic_bool s_last_sub_audio_on;
static atomic_int s_sub_audio_err;
static atomic_bool s_inject_during_sub_audio;

/* Wrapped xiaotai_media_take / xiaotai_media_submit instrumentation */
static atomic_uint s_take_calls;
static atomic_uint s_take_audio_delivered;
static atomic_uint s_take_video_delivered;
static atomic_bool s_take_thread_ok = true;
static atomic_bool s_take_supply_audio;
static atomic_bool s_take_supply_video_idr;
static atomic_bool s_take_supply_video_delta;
static atomic_bool s_hold_in_take;
static atomic_int s_take_held_sink_result;

static atomic_uint s_submit_calls;
static atomic_uint s_submit_audio;
static atomic_uint s_submit_video;
static atomic_uint_least64_t s_last_submit_gen;
static atomic_uint s_last_submit_ts;
static atomic_bool s_last_submit_key;
static atomic_bool s_hold_in_submit;
static atomic_bool s_fail_next_pump_task, fail_owner, defer_owner;
static xiaotai_task_fn_t real_owner;
static atomic_uint pause_audio;
static void delayed_owner(void *arg)
{
    assert(xiaotai_signal_take(&s_hold_release, 3000));
    real_owner(arg);
}
static atomic_uint held_checks;
void live_pump_test_held_pending(bool pending)
{
    assert(!pending);
    atomic_fetch_add(&held_checks, 1);
}
void live_pump_test_audio_window(unsigned phase)
{
    if (atomic_compare_exchange_strong(&pause_audio, &phase, 0)) {
        xiaotai_signal_give(&s_hold_entered);
        assert(xiaotai_signal_take(&s_hold_release, 3000));
    }
}
static atomic_uint s_live_pump_task_creates;
static atomic_uint s_cloud_rtc_task_creates;
static atomic_uint s_cloud_renew_task_creates;

static const uint8_t k_h264_idr[] = {0, 0, 1, 7, 1, 0, 0, 1, 8, 1, 0, 0, 1, 5, 0xAA};
static const uint8_t k_h264_delta[] = {0, 0, 1, 0x41, 0xBB};

/* Clock / random wraps for cloud login */
bool __wrap_xiaotai_clock_synced(void) { return true; }
int64_t __wrap_xiaotai_clock_unix_ms(void) { return 1700000000000LL; }
uint32_t __wrap_xiaotai_random(void) { return 0x12345678U; }

xiaotai_err_t __real_xiaotai_task_create(const xiaotai_task_config_t *config, xiaotai_task_t *task);
xiaotai_err_t __wrap_xiaotai_task_create(const xiaotai_task_config_t *config, xiaotai_task_t *task)
{
    if (config && config->name) {
        if (strcmp(config->name, "live_pump") == 0) {
            assert(config->stack == XIAOTAI_MEM_BULK);
            assert(config->priority == 6U);
            atomic_fetch_add(&s_live_pump_task_creates, 1U);
            if (atomic_exchange(&s_fail_next_pump_task, false)) {
                return XIAOTAI_ERR_NO_MEM;
            }
        } else if (strcmp(config->name, "cloud_rtc") == 0) {
            assert(config->stack == XIAOTAI_MEM_BULK);
            assert(config->priority == 6U);
            atomic_fetch_add(&s_cloud_rtc_task_creates, 1U);
            if (atomic_exchange(&fail_owner, false)) return XIAOTAI_ERR_NO_MEM;
            if (atomic_exchange(&defer_owner, false)) {
                xiaotai_task_config_t delayed = *config;
                real_owner = config->entry;
                delayed.entry = delayed_owner;
                return __real_xiaotai_task_create(&delayed, task);
            }
        } else if (strcmp(config->name, "cloud_renew") == 0) {
            assert(config->stack == XIAOTAI_MEM_BULK);
            atomic_fetch_add(&s_cloud_renew_task_creates, 1U);
        }
    }
    return __real_xiaotai_task_create(config, task);
}

xiaotai_frame_result_t __real_xiaotai_media_take(uint64_t generation, xiaotai_frame_kind_t kind,
                                                 xiaotai_frame_sink_t sink);
xiaotai_frame_result_t __wrap_xiaotai_media_take(uint64_t generation, xiaotai_frame_kind_t kind,
                                                 xiaotai_frame_sink_t sink)
{
#ifdef AUDIO_ONLY_REPLAY
    assert(kind == XIAOTAI_FRAME_AUDIO);
#endif
    atomic_fetch_add(&s_take_calls, 1U);
    if (pthread_equal(pthread_self(), s_business_thread) ||
        (atomic_load(&s_owner_set) && pthread_equal(pthread_self(), s_owner_thread))) {
        atomic_store(&s_take_thread_ok, false);
    }
    if (kind == XIAOTAI_FRAME_AUDIO && atomic_exchange(&s_hold_in_take, false)) {
        xiaotai_signal_give(&s_hold_entered);
        assert(xiaotai_signal_take(&s_hold_release, 3000));
        uint8_t pcm[XIAOTAI_PCMA_UP_BYTES];
        memset(pcm, 0x55, sizeof(pcm));
        xiaotai_media_frame_t frame = {
            .format = XIAOTAI_FRAME_PCMA,
            .data = pcm,
            .size = sizeof(pcm),
            .timestamp_ms = 777U,
            .key = false,
        };
        xiaotai_frame_result_t r = sink(generation, &frame);
        atomic_store(&s_take_held_sink_result, (int)r);
        return r;
    }
    if (kind == XIAOTAI_FRAME_AUDIO && atomic_load(&s_take_audio_burst_rem) > 0U) {
        const unsigned seq = atomic_fetch_add(&s_take_audio_burst_seq, 1U);
        uint8_t pcm[XIAOTAI_PCMA_UP_BYTES];
        memset(pcm, atomic_load(&s_supply_silence) ? 0xd5 : (uint8_t)(0x40U + (seq & 0x3FU)), sizeof(pcm));
        xiaotai_media_frame_t frame = {
            .format = XIAOTAI_FRAME_PCMA,
            .data = pcm,
            .size = sizeof(pcm),
            .timestamp_ms = 9000U + seq * 20U,
            .key = false,
        };
        xiaotai_frame_result_t r = sink(generation, &frame);
        if (r == XIAOTAI_FRAME_OK) {
            atomic_fetch_add(&s_take_audio_delivered, 1U);
        } else if (r == XIAOTAI_FRAME_AGAIN) {
            atomic_fetch_add(&s_take_audio_again_cnt, 1U);
        }
        /* The pipeline consumes the frame even when the sink returns AGAIN. */
        atomic_fetch_sub(&s_take_audio_burst_rem, 1U);
        return r;
    }
    if (kind == XIAOTAI_FRAME_AUDIO && atomic_exchange(&s_take_supply_audio, false)) {
        uint8_t pcm[XIAOTAI_PCMA_UP_BYTES];
        memset(pcm, 0x33, sizeof(pcm));
        xiaotai_media_frame_t frame = {
            .format = XIAOTAI_FRAME_PCMA,
            .data = pcm,
            .size = sizeof(pcm),
            .timestamp_ms = 1234U,
            .key = false,
        };
        xiaotai_frame_result_t r = sink(generation, &frame);
        if (r == XIAOTAI_FRAME_OK) atomic_fetch_add(&s_take_audio_delivered, 1U);
        return r;
    }
    if (kind == XIAOTAI_FRAME_VIDEO && atomic_exchange(&s_take_supply_video_idr, false)) {
        xiaotai_media_frame_t frame = {
            .format = XIAOTAI_FRAME_H264,
            .data = k_h264_idr,
            .size = sizeof(k_h264_idr),
            .timestamp_ms = 2345U,
            .key = true,
        };
        xiaotai_frame_result_t r = sink(generation, &frame);
        if (r == XIAOTAI_FRAME_OK) atomic_fetch_add(&s_take_video_delivered, 1U);
        return r;
    }
    if (kind == XIAOTAI_FRAME_VIDEO && atomic_exchange(&s_take_supply_video_delta, false)) {
        xiaotai_media_frame_t frame = {
            .format = XIAOTAI_FRAME_H264,
            .data = k_h264_delta,
            .size = sizeof(k_h264_delta),
            .timestamp_ms = 2385U,
            .key = false,
        };
        xiaotai_frame_result_t r = sink(generation, &frame);
        if (r == XIAOTAI_FRAME_OK) atomic_fetch_add(&s_take_video_delivered, 1U);
        return r;
    }
    /* Exercise real linkage when no synthetic frame is queued. */
    (void)__real_xiaotai_media_take(generation, kind, sink);
    return XIAOTAI_FRAME_AGAIN;
}

xiaotai_frame_result_t __real_xiaotai_media_submit(uint64_t generation, const xiaotai_media_frame_t *frame);
xiaotai_frame_result_t __wrap_xiaotai_media_submit(uint64_t generation, const xiaotai_media_frame_t *frame)
{
    if (atomic_exchange(&s_hold_in_submit, false)) {
        xiaotai_signal_give(&s_hold_entered);
        assert(xiaotai_signal_take(&s_hold_release, 3000));
    }
    /* Before the counters below: the main thread checks these results as soon
     * as it sees the count move. */
    if (atomic_exchange(&s_run_on_frame_guard_check, false)) {
        const uint64_t g = atomic_load(&s_owner_guard_gen);
        atomic_store(&s_on_frame_start_err, (int)s_pump.start(g, 3, 9));
        atomic_store(&s_on_frame_stop_err, (int)s_pump.stop(g));
    }
    atomic_fetch_add(&s_submit_calls, 1U);
    atomic_store(&s_last_submit_gen, generation);
    atomic_store(&s_last_submit_ts, frame->timestamp_ms);
    atomic_store(&s_last_submit_key, frame->key);
    if (frame->format == XIAOTAI_FRAME_PCMA) {
        assert(frame->size == XIAOTAI_PCMA_UP_BYTES && frame->data[0] == 0x7A);
        atomic_fetch_add(&s_submit_audio, 1U);
    } else {
        assert(frame->format == XIAOTAI_FRAME_H264 && frame->size == sizeof(k_h264_idr) && frame->key);
        atomic_fetch_add(&s_submit_video, 1U);
    }
    /* Verify real symbol is linked (returns INACTIVE when media pipeline isn't started). */
    (void)__real_xiaotai_media_submit(generation, frame);
    xiaotai_signal_give(&s_submit_sig);
    return XIAOTAI_FRAME_OK;
}

/* Mock HTTP server for cloud session login & ai_access */
static void mock_http(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *r)
{
    (void)ctx;
    const char *body = "{\"code\":200,\"data\":{\"peer_id\":\"agent\",\"device_id\":\"peer\",\"token\":\"access\"}}";
    if (strstr(q->url, "/services")) {
        body = "{\"device-srv\":\"http://dev.test\",\"call-srv\":\"http://call.test\","
               "\"ai-srv\":\"http://ai.test\",\"tirtc-srv\":\"http://rtc.test\",\"mqtt-srv\":\"mqtt://broker.test\"}";
    } else if (strstr(q->url, "/device/token")) {
        body = "{\"code\":200,\"data\":{\"mqtt_token\":\"test\"}}";
    }
    r->body = (const uint8_t *)body;
    r->body_size = strlen(body);
    r->status = 200;
}

/* Mock TiRTC backend */
static xiaotai_err_t rtc_start_cb(void *self, const xiaotai_rtc_start_t *o,
                                  const xiaotai_rtc_upcalls_t *u, int *detail)
{
    (void)self;
    (void)o;
    (void)detail;
    s_owner_thread = pthread_self();
    atomic_store(&s_owner_set, true);
    s_rtc_up = *u;
    s_rtc_up.on_system(s_rtc_up.ctx, XIAOTAI_RTC_SYSTEM_STARTED, 0);
    return XIAOTAI_OK;
}

static atomic_bool hold_poll, invalid_end;
static _Thread_local bool waiting_control;
void __real_xiaotai_delay_ms(uint32_t);
void __wrap_xiaotai_delay_ms(uint32_t ms)
{
    assert(!waiting_control);
    __real_xiaotai_delay_ms(ms);
}

static unsigned rtc_poll_cb(void *self)
{
    if (atomic_exchange(&invalid_end, false)) {
        static const uint8_t end[] = "{\"method\":\"end_session\"}";
        /* An old connection and invalid JSON with a trailing NUL must
         * both leave this run open, just as in the business decoder. */
        s_rtc_up.on_command(s_rtc_up.ctx, 8, 0x2100, end, sizeof end - 1);
        s_rtc_up.on_command(s_rtc_up.ctx, 7, 0x2100, end, sizeof end);
        xiaotai_signal_give(&s_hold_entered);
    }
    if (atomic_exchange(&hold_poll, false)) {
        xiaotai_signal_give(&s_hold_entered);
        assert(xiaotai_signal_take(&s_hold_release, 4000));
    }
    (void)self;
    if (atomic_exchange(&s_accept_inbound, false)) {
        s_rtc_up.on_inbound(s_rtc_up.ctx, 7);
    }
    if (atomic_exchange(&s_run_owner_guard_check, false)) {
        const uint64_t g = atomic_load(&s_owner_guard_gen);
        atomic_store(&s_owner_start_same_err, (int)s_pump.start(g, 3, 9));
        atomic_store(&s_owner_start_new_err, (int)s_pump.start(g + 100U, 3, 9));
        atomic_store(&s_owner_stop_err, (int)s_pump.stop(g));
        xiaotai_signal_give(&s_owner_check_done);
    }
    if (atomic_exchange(&s_inject_down_audio, false)) {
        uint8_t pcm[XIAOTAI_PCMA_UP_BYTES];
        memset(pcm, 0x7A, sizeof(pcm));
        xiaotai_rtc_frame_t wire = {
            .media = XIAOTAI_RTC_MEDIA_AUDIO,
            .stream = (uint8_t)atomic_load(&s_down_audio_stream),
            .timestamp_ms = 5555U,
            .key = false,
            .codec = XIAOTAI_RTC_VIDEO_NONE,
        };
        s_rtc_up.on_frame(s_rtc_up.ctx, 7, &wire, pcm, sizeof(pcm));
    }
    if (atomic_exchange(&s_inject_remote_audio_sub, false)) {
        s_rtc_up.on_subscription(s_rtc_up.ctx, 7, XIAOTAI_RTC_MEDIA_AUDIO,
                                 (uint8_t)atomic_load(&s_remote_audio_sub_stream),
                                 true, atomic_load(&s_remote_audio_sub_on));
        xiaotai_signal_give(&s_remote_sub_done);
    }
    if (atomic_exchange(&s_inject_down_video, false)) {
        xiaotai_rtc_frame_t wire = {
            .media = XIAOTAI_RTC_MEDIA_VIDEO,
            .stream = (uint8_t)atomic_load(&s_down_video_stream),
            .timestamp_ms = 6666U,
            .key = true,
            .codec = XIAOTAI_RTC_VIDEO_H264,
        };
        s_rtc_up.on_frame(s_rtc_up.ctx, 7, &wire, k_h264_idr, sizeof(k_h264_idr));
    }
    return 0;
}

static xiaotai_err_t rtc_connect_service_cb(void *self, const char *peer, const char *token,
                                            uint32_t request, int *detail)
{
    (void)self;
    (void)peer;
    (void)token;
    (void)detail;
    s_rtc_up.on_connected(s_rtc_up.ctx, request, 7, XIAOTAI_RTC_END_NONE, 0);
    return XIAOTAI_OK;
}

static xiaotai_err_t rtc_disconnect_cb(void *self, xiaotai_rtc_conn_t conn, int *detail)
{
    (void)self;
    (void)detail;
    s_rtc_up.on_closed(s_rtc_up.ctx, conn);
    return XIAOTAI_OK;
}

static xiaotai_err_t rtc_stop_cb(void *self, int *detail)
{
    (void)self;
    (void)detail;
    s_rtc_up.on_system(s_rtc_up.ctx, XIAOTAI_RTC_SYSTEM_STOPPED, 0);
    return XIAOTAI_OK;
}

static void rtc_uninit_cb(void *self)
{
    (void)self;
    atomic_store(&s_owner_set, false);
}

static xiaotai_err_t rtc_send_cb(void *self, xiaotai_rtc_conn_t conn, const xiaotai_rtc_frame_t *wire,
                                 const uint8_t *data, size_t size, int *detail)
{
    (void)self;
    (void)conn;
    (void)detail;
    if (wire->media == XIAOTAI_RTC_MEDIA_AUDIO) {
        if (atomic_load(&s_record_audio_fifo)) {
            assert(size == XIAOTAI_PCMA_UP_BYTES);
            const unsigned idx = atomic_load(&s_fifo_count);
            assert(idx < sizeof(s_fifo_ts) / sizeof(s_fifo_ts[0]));
            s_fifo_ts[idx] = wire->timestamp_ms;
            s_send_us[idx] = xiaotai_time_us();
            s_fifo_byte[idx] = data[0];
            if (atomic_exchange(&s_block_audio, false)) {
                xiaotai_signal_give(&s_hold_entered);
                assert(xiaotai_signal_take(&s_hold_release, 3000));
            }
            if (atomic_exchange(&s_end_in_send, false)) {
                static const uint8_t end[] = "{\"method\":\"end_session\"}";
                s_rtc_up.on_command(s_rtc_up.ctx, conn, 0x2100, end, sizeof end - 1);
            }
            for (size_t i = 0; i < size; ++i) assert(data[i] == s_fifo_byte[idx]);
            atomic_store(&s_fifo_count, idx + 1U);
        } else {
            assert(size == XIAOTAI_PCMA_UP_BYTES && data[0] == 0x33);
        }
        atomic_store(&s_last_sent_audio_stream, wire->stream);
        atomic_store(&s_last_sent_audio_ts, wire->timestamp_ms);
        atomic_fetch_add(&s_sent_audio, 1U);
    } else {
        assert(wire->media == XIAOTAI_RTC_MEDIA_VIDEO && wire->codec == XIAOTAI_RTC_VIDEO_H264);
        if (atomic_exchange(&s_hold_video_send, false)) {
            xiaotai_signal_give(&s_video_send_entered);
            assert(xiaotai_signal_take(&s_video_send_release, 3000));
        }
        atomic_store(&s_last_sent_video_stream, wire->stream);
        atomic_store(&s_last_sent_video_ts, wire->timestamp_ms);
        atomic_store(&s_last_sent_video_key, wire->key);
        atomic_fetch_add(&s_sent_video, 1U);
    }
    xiaotai_signal_give(&s_sent_sig);
    return XIAOTAI_OK;
}

static xiaotai_err_t rtc_subscribe_audio_cb(void *self, xiaotai_rtc_conn_t conn,
                                            uint8_t stream, bool on, int *detail)
{
    (void)self;
    *detail = 0;
    atomic_store(&s_last_sub_audio_stream, stream);
    atomic_store(&s_last_sub_audio_on, on);
    atomic_fetch_add(&s_sub_audio_calls, 1U);
    if (atomic_exchange(&s_inject_during_sub_audio, false)) {
        uint8_t pcm[XIAOTAI_PCMA_UP_BYTES];
        memset(pcm, 0x7A, sizeof(pcm));
        xiaotai_rtc_frame_t w0 = {
            .media = XIAOTAI_RTC_MEDIA_AUDIO, .stream = 0U,
            .timestamp_ms = 5559U, .key = false, .codec = XIAOTAI_RTC_VIDEO_NONE,
        };
        s_rtc_up.on_frame(s_rtc_up.ctx, conn, &w0, pcm, sizeof(pcm));
        xiaotai_rtc_frame_t w10 = {
            .media = XIAOTAI_RTC_MEDIA_AUDIO, .stream = 10U,
            .timestamp_ms = 5560U, .key = false, .codec = XIAOTAI_RTC_VIDEO_NONE,
        };
        s_rtc_up.on_frame(s_rtc_up.ctx, conn, &w10, pcm, sizeof(pcm));
        xiaotai_rtc_frame_t w14 = {
            .media = XIAOTAI_RTC_MEDIA_AUDIO, .stream = 14U,
            .timestamp_ms = 5561U, .key = false, .codec = XIAOTAI_RTC_VIDEO_NONE,
        };
        s_rtc_up.on_frame(s_rtc_up.ctx, conn, &w14, pcm, sizeof(pcm));
    }
    return (xiaotai_err_t)atomic_load(&s_sub_audio_err);
}

xiaotai_rtc_backend_t xiaotai_rtc_tirtc(const xiaotai_rtc_tirtc_config_t *config)
{
    static const xiaotai_rtc_backend_ops_t ops = {
        .start = rtc_start_cb,
        .stop = rtc_stop_cb,
        .uninit = rtc_uninit_cb,
        .poll = rtc_poll_cb,
        .connect_service = rtc_connect_service_cb,
        .connect = rtc_connect_service_cb,
        .disconnect = rtc_disconnect_cb,
        .send = rtc_send_cb,
        .subscribe_audio = rtc_subscribe_audio_cb,
    };
    s_rtc_cfg = *config;
    return (xiaotai_rtc_backend_t){.ops = &ops, .self = &s_rtc_cfg};
}

static void on_rtc_event(const xiaotai_event_t *e, void *ctx)
{
    (void)ctx;
    assert(e->size == sizeof(s_events[0]));
    xiaotai_cloud_service_rtc_event ev;
    memcpy(&ev, e->data, sizeof(ev));
    unsigned idx = atomic_load(&s_ev_pub);
    assert(idx < sizeof(s_events) / sizeof(s_events[0]));
    s_events[idx] = ev;
    atomic_fetch_add(&s_ev_pub, 1U);
    xiaotai_signal_give(&s_rtc_ev_sig);
    if (ev.state == RTC(CLOSED) &&
        ev.generation == atomic_load(&s_relaunch_on_closed_gen) &&
        atomic_exchange(&s_relaunch_on_closed_gen, 0U) == ev.generation) {
        const uint64_t next_gen = atomic_load(&s_relaunch_next_gen);
        const xiaotai_err_t rc = CS(rtc_start)(s_relaunch_session, RTC(LISTEN), next_gen);
        atomic_store(&s_relaunch_result, (int)rc);
        xiaotai_signal_give(&s_relaunch_done);
    }
}

static xiaotai_err_t fw_init(void)
{
    return xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC, on_rtc_event, NULL);
}

static void fw_restart(void) {}

static void expect_rtc(uint64_t gen, xiaotai_cloud_service_rtc_state st)
{
    while (atomic_load(&s_ev_pub) == s_ev_cons) {
        assert(xiaotai_signal_take(&s_rtc_ev_sig, 3000));
    }
    xiaotai_cloud_service_rtc_event ev = s_events[s_ev_cons++];
    assert(ev.generation == gen && ev.state == st);
}

static void wait_u32(atomic_uint *counter, unsigned target)
{
    int64_t deadline = xiaotai_time_us() + 3000000LL;
    while (atomic_load(counter) < target) {
        assert(xiaotai_time_us() < deadline);
        xiaotai_delay_ms(1);
    }
    assert(atomic_load(counter) == target);
}

static void produce_audio_burst(unsigned count)
{
    atomic_store(&s_take_audio_burst_rem, count);
    const int64_t deadline = xiaotai_time_us() + 3000000LL;
    while (atomic_load(&s_take_audio_burst_rem)) {
        assert(xiaotai_time_us() < deadline);
        xiaotai_delay_ms(1);
    }
}

/* Exercise the PCMA boundary shared by calls and live view. The media
 * silence fence cannot revoke frames already copied into the RTC FIFO. */
static void check_silence_tail(uint64_t gen, bool video_busy, bool hold)
{
    atomic_store(&s_fifo_count, 0U);
    atomic_store(&s_take_audio_burst_seq, 0U);
    atomic_store(&s_take_audio_again_cnt, 0U);
    atomic_store(&s_record_audio_fifo, true);
    if (video_busy) {
        atomic_store(&s_hold_video_send, true);
        atomic_store(&s_take_supply_video_idr, true);
        assert(xiaotai_signal_take(&s_video_send_entered, 3000));
    } else {
        atomic_store(&hold_poll, true);
        s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
        assert(xiaotai_signal_take(&s_hold_entered, 3000));
    }

    produce_audio_burst(8U);
    assert(!atomic_load(&s_take_audio_again_cnt) && !atomic_load(&s_fifo_count));
    if (hold) {
        uint64_t ticket = 0, other = 42;
        assert(CS(rtc_hold_audio)(0, &other) == XIAOTAI_ERR_INVALID_ARG);
        assert(CS(rtc_hold_audio)(gen, NULL) == XIAOTAI_ERR_INVALID_ARG);
        assert(CS(rtc_hold_audio)(gen - 1, &other) == XIAOTAI_ERR_INVALID_STATE);
        assert(!CS(rtc_hold_audio)(gen, &ticket) && ticket);
        const int64_t cut = xiaotai_time_us();
        assert(CS(rtc_hold_audio)(gen, &other) == XIAOTAI_ERR_BUSY && other == 42);
        assert(CS(rtc_resume_audio)(0, ticket) == XIAOTAI_ERR_INVALID_ARG);
        assert(CS(rtc_resume_audio)(gen, 0) == XIAOTAI_ERR_INVALID_ARG);
        assert(CS(rtc_resume_audio)(gen + 1, ticket) == XIAOTAI_ERR_INVALID_STATE);
        assert(CS(rtc_resume_audio)(gen, ticket + 1) == XIAOTAI_ERR_INVALID_STATE);
        produce_audio_burst(1U);
        assert(atomic_load(&s_take_audio_again_cnt) == 1U);
        atomic_store(&s_supply_silence, true);
        assert(!CS(rtc_resume_audio)(gen, ticket));
        produce_audio_burst(1U);
        xiaotai_signal_give(video_busy ? &s_video_send_release : &s_hold_release);
        wait_u32(&s_fifo_count, 1);
        assert(s_fifo_ts[0] == 9180 && s_fifo_byte[0] == 0xd5 && s_send_us[0] >= cut);
        atomic_store(&s_supply_silence, false);
        atomic_store(&s_block_audio, true);
        produce_audio_burst(1U);
        assert(xiaotai_signal_take(&s_hold_entered, 3000));
        produce_audio_burst(8U);
        assert(!CS(rtc_hold_audio)(gen, &other) && other && other != ticket);
        const int64_t second = xiaotai_time_us();
        assert(CS(rtc_resume_audio)(gen, ticket) == XIAOTAI_ERR_INVALID_STATE);
        atomic_store(&s_supply_silence, true);
        assert(!CS(rtc_resume_audio)(gen, other));
        assert(CS(rtc_resume_audio)(gen, other) == XIAOTAI_ERR_INVALID_STATE);
        produce_audio_burst(1U);
        xiaotai_signal_give(&s_hold_release);
        wait_u32(&s_fifo_count, 3);
        assert(s_fifo_ts[1] == 9200 && s_fifo_byte[1] == 0x4a && s_send_us[1] <= second);
        assert(s_fifo_ts[2] == 9380 && s_fifo_byte[2] == 0xd5 && s_send_us[2] >= second);
        atomic_store(&s_supply_silence, false);
        produce_audio_burst(1U);
        wait_u32(&s_fifo_count, 4);
        assert(s_fifo_ts[3] == 9400 && s_fifo_byte[3] == 0x54);
        atomic_store(&s_record_audio_fifo, false);
        return;
    }
    atomic_store(&s_supply_silence, true);
    produce_audio_burst(1U); /* The first silent block meets a full queue. */
    assert(atomic_load(&s_take_audio_again_cnt) == 1U);
    xiaotai_signal_give(video_busy ? &s_video_send_release : &s_hold_release);
    wait_u32(&s_fifo_count, 8U);
    for (unsigned i = 0; i < 8U; ++i) {
        assert(s_fifo_ts[i] == 9000U + 20U * i && s_fifo_byte[i] == 0x40U + i);
    }
    /* One missing block makes a 40 ms timestamp gap. After recovery,
     * every new silent block must arrive at its original 20 ms cadence. */
    for (unsigned i = 8U; i < 16U; ++i) {
        produce_audio_burst(1U);
        wait_u32(&s_fifo_count, i + 1U);
        assert(s_fifo_byte[i] == 0xd5);
        assert(s_fifo_ts[i] - s_fifo_ts[i - 1U] == (i == 8U ? 40U : 20U));
    }
    assert(atomic_load(&s_take_audio_again_cnt) == 1U);
    atomic_store(&s_supply_silence, false);
    atomic_store(&s_record_audio_fifo, false);
}

static void stop_rtc_and_drain(xiaotai_cloud_service_session *s, uint64_t gen)
{
    while (CS(rtc_start)(s, RTC(IDLE), gen) == XIAOTAI_ERR_BUSY) {
        xiaotai_delay_ms(1);
    }
    assert(CS(rtc_start)(s, RTC(IDLE), gen) == XIAOTAI_OK);
}

typedef struct {
    xiaotai_live_pump_t pump;
    uint64_t gen;
    atomic_bool started;
    atomic_bool finished;
    atomic_int result;
} stop_thread_arg_t;

/* Test-only interleaving hook invoked inside live_pump_stop under LIVE_PUMP_INTERLEAVING_TEST. */
void live_pump_test_stop_window(uint64_t gen);
void live_pump_test_stop_window(uint64_t gen)
{
    if (atomic_load(&s_aba_armed) && gen == atomic_load(&s_aba_trap_gen) &&
        atomic_exchange(&s_aba_armed, false)) {
        xiaotai_signal_give(&s_aba_entered);
        assert(xiaotai_signal_take(&s_aba_release, 3000));
    }
}

static void *stop_thread_main(void *p)
{
    stop_thread_arg_t *arg = (stop_thread_arg_t *)p;
    atomic_store(&arg->started, true);
    xiaotai_err_t err = arg->pump.stop(arg->gen);
    atomic_store(&arg->result, (int)err);
    atomic_store(&arg->finished, true);
    return NULL;
}

static void *get_provider(void *out)
{
    assert(xiaotai_net_live_pump_get(out) == XIAOTAI_OK);
    return NULL;
}

/* Keep RTC connected after stopping the pump. A full FIFO must never
 * survive even when the first backend send is still in progress. */
static void stop_with_backlog(uint64_t gen, bool remote)
{
    atomic_store(&s_fifo_count, 0);
    atomic_store(&s_take_audio_burst_seq, 0);
    atomic_store(&s_take_audio_again_cnt, 0);
    atomic_store(&s_record_audio_fifo, true);
    atomic_store(&s_block_audio, true);
    produce_audio_burst(1);
    assert(xiaotai_signal_take(&s_hold_entered, 3000));
    produce_audio_burst(8);
    assert(!atomic_load(&s_take_audio_again_cnt));
    if (remote) atomic_store(&s_end_in_send, true);
    else assert(!s_pump.stop(gen));
    for (int i = 0; i < 2; ++i) {
        atomic_store(&hold_poll, true);
        xiaotai_signal_give(&s_hold_release);
        s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
        assert(xiaotai_signal_take(&s_hold_entered, 3000));
    }
    fprintf(stderr, "after pump stop: %u sends\n", atomic_load(&s_fifo_count));
    assert(atomic_load(&s_fifo_count) == 1 && s_fifo_ts[0] == 9000);
    uint64_t ticket;
    assert(CS(rtc_hold_audio)(gen, &ticket) == XIAOTAI_ERR_INVALID_STATE);
    atomic_store(&s_record_audio_fifo, false);
    xiaotai_signal_give(&s_hold_release);
    if (remote) assert(!s_pump.stop(gen));
    assert(s_pump.stop(gen) == XIAOTAI_ERR_INVALID_STATE);
}

int main(void)
{
    s_business_thread = pthread_self();
    assert(xiaotai_signal_init(&s_rtc_ev_sig) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&s_sent_sig) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&s_submit_sig) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&s_hold_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&s_hold_release) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&s_owner_check_done) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&s_aba_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&s_aba_release) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&s_video_send_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&s_video_send_release) == XIAOTAI_OK);

    static const xiaotai_module_t mod = {.name = "live_pump_test", .init = fw_init};
    static const xiaotai_module_t *mods[] = {&mod};
    const xiaotai_framework_config_t fcfg = {
        .modules = mods,
        .module_count = 1,
        .restart = fw_restart,
    };
    assert(xiaotai_framework_start(&fcfg) == XIAOTAI_OK);
    xiaotai_http_host_set_responder(mock_http, NULL, true);

    /* Exported provider getter contract: NULL rejected, sentinel untouched on error, value-filled on OK */
    assert(xiaotai_net_live_pump_get(NULL) == XIAOTAI_ERR_INVALID_ARG);
    pthread_t getters[8];
    xiaotai_live_pump_t providers[8];
    for (size_t i = 0; i < 8; ++i)
        assert(!pthread_create(&getters[i], NULL, get_provider, &providers[i]));
    for (size_t i = 0; i < 8; ++i) {
        assert(!pthread_join(getters[i], NULL));
        assert(providers[i].start == providers[0].start && providers[i].stop == providers[0].stop);
    }
    xiaotai_live_pump_t pump;
    memset(&pump, 0xA5, sizeof(pump));
    assert(xiaotai_net_live_pump_get(&pump) == XIAOTAI_OK);
    assert(pump.start != NULL && pump.stop != NULL);
    s_pump = pump;

    /* Zero generation & pre-RTC rejections */
    assert(pump.start(0, 3, 9) == XIAOTAI_ERR_INVALID_ARG);
    assert(pump.stop(0) == XIAOTAI_ERR_INVALID_ARG);
    assert(pump.start(1, 3, 9) == XIAOTAI_ERR_INVALID_STATE);
    assert(pump.stop(1) == XIAOTAI_ERR_INVALID_STATE);

    xiaotai_cloud_service_session_options opts = {
        .builtin_url = "http://srv.test/services",
        .http_ms = 2000,
        .bind_budget_ms = 5000,
        .cleanup_margin_ms = 1000,
    };
    xiaotai_cloud_service_session *s = NULL;
    assert(CS(session_create)(&opts, &s) == XIAOTAI_OK);
    xiaotai_cloud_service_login_fields login = {
        .identity = {.device_id = "fixture", .device_key = "secret"},
        .fingerprint = "fp00112233445566",
    };
    assert(CS(session_login)(s, &login, 1000) == XIAOTAI_OK);

#ifdef AUDIO_ONLY_REPLAY
    for (uint64_t g = 1; g <= 2; ++g) {
        xiaotai_cloud_service_access peer = {0};
        assert(!CS(call_info)(s, "peer", "abc", &peer));
        assert(!CS(rtc_start)(s, RTC(DIAL), g));
        expect_rtc(g, RTC(READY));
        assert(!pump.start(g, 10, 0));
        assert(!CS(rtc_connect)(s, g, peer.ref));
        expect_rtc(g, RTC(CONNECTED));
        assert(pump.stop(g + 1) == XIAOTAI_ERR_INVALID_STATE);
        stop_with_backlog(g, false);
        stop_rtc_and_drain(s, g);
        expect_rtc(g, RTC(ENDED));
        expect_rtc(g, RTC(CLOSED));
    }
    goto cleanup;
#endif
    /* ---- Case 1 & 2: single bind, CONNECTED gate, uplink + downlink ---- */
    xiaotai_cloud_service_access access = {0};
    assert(CS(ai_access)(s, &access) == XIAOTAI_OK);
    assert(CS(rtc_start)(s, RTC(DIAL), 1) == XIAOTAI_OK);
    expect_rtc(1, RTC(READY));

    /* Bind once on business worker before CONNECTED */
    assert(pump.start(1, 3, 9) == XIAOTAI_OK);
    /* Duplicate start for same generation must be rejected */
    assert(pump.start(1, 3, 9) == XIAOTAI_ERR_INVALID_STATE);
    /* Direct bridge bind must also see it is already bound once */
    xiaotai_cloud_media_bridge_options dup_opt = {.audio_stream = 3, .video_stream = 9, .downlink = NULL};
    xiaotai_frame_sink_t dup_sink = (xiaotai_frame_sink_t)1;
    assert(xiaotai_cloud_media_bridge_bind(s, 1, &dup_opt, &dup_sink) == XIAOTAI_ERR_INVALID_STATE);
    assert(dup_sink == NULL);

    /* Before CONNECTED: independent worker MUST NOT call take */
    xiaotai_delay_ms(40);
    assert(atomic_load(&s_take_calls) == 0U);

    /* Transition to CONNECTED */
    assert(CS(rtc_connect)(s, 1, access.ref) == XIAOTAI_OK);
    expect_rtc(1, RTC(CONNECTED));

    /* Uplink audio & video (IDR then delta) */
    atomic_store(&s_take_supply_audio, true);
    atomic_store(&s_take_supply_video_idr, true);
    wait_u32(&s_sent_audio, 1U);
    wait_u32(&s_sent_video, 1U);
    assert(atomic_load(&s_last_sent_audio_stream) == 3U);
    assert(atomic_load(&s_last_sent_audio_ts) == 1234U);
    assert(atomic_load(&s_last_sent_video_stream) == 9U);
    assert(atomic_load(&s_last_sent_video_ts) == 2345U);
    assert(atomic_load(&s_last_sent_video_key) == true);
    assert(atomic_load(&s_take_audio_delivered) == 1U);
    assert(atomic_load(&s_take_video_delivered) == 1U);
    assert(atomic_load(&s_take_thread_ok) == true);

    atomic_store(&s_take_supply_video_delta, true);
    wait_u32(&s_sent_video, 2U);
    assert(atomic_load(&s_last_sent_video_ts) == 2385U);
    assert(atomic_load(&s_last_sent_video_key) == false);

    /* Downlink audio & video -> submit */
    atomic_store(&s_down_audio_stream, 3U);
    atomic_store(&s_down_video_stream, 9U);
    atomic_store(&s_inject_down_audio, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    wait_u32(&s_submit_audio, 1U);
    assert(atomic_load(&s_last_submit_gen) == 1U);
    assert(atomic_load(&s_last_submit_ts) == 5555U);

    atomic_store(&s_inject_down_video, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    wait_u32(&s_submit_video, 1U);
    assert(atomic_load(&s_last_submit_gen) == 1U);
    assert(atomic_load(&s_last_submit_ts) == 6666U);
    assert(atomic_load(&s_last_submit_key) == true);

    /* ---- Case 5: RTC owner thread / drive callback protection ---- */
    atomic_store(&s_owner_guard_gen, 1U);
    atomic_store(&s_run_owner_guard_check, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    assert(xiaotai_signal_take(&s_owner_check_done, 3000));
    assert(atomic_load(&s_owner_start_same_err) == XIAOTAI_ERR_INVALID_STATE);
    assert(atomic_load(&s_owner_start_new_err) == XIAOTAI_ERR_INVALID_STATE);
    assert(atomic_load(&s_owner_stop_err) == XIAOTAI_ERR_INVALID_STATE);

    atomic_store(&s_run_on_frame_guard_check, true);
    atomic_store(&s_inject_down_audio, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    wait_u32(&s_submit_audio, 2U);
    assert(atomic_load(&s_on_frame_start_err) == XIAOTAI_ERR_INVALID_STATE);
    assert(atomic_load(&s_on_frame_stop_err) == XIAOTAI_ERR_INVALID_STATE);

    /* ---- Case 3a: stop(g) seals admission first, retries BUSY until downlink drains ---- */
    unsigned submit_before = atomic_load(&s_submit_calls);
    atomic_store(&s_hold_in_submit, true);
    atomic_store(&s_inject_down_audio, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    assert(xiaotai_signal_take(&s_hold_entered, 3000));

    stop_thread_arg_t st1 = {.pump = pump, .gen = 1};
    pthread_t th1;
    assert(pthread_create(&th1, NULL, stop_thread_main, &st1) == 0);
    while (!atomic_load(&st1.started)) xiaotai_delay_ms(1);
    xiaotai_delay_ms(25);
    /* Must NOT have returned while downlink callback is in flight */
    assert(!atomic_load(&st1.finished));
    /* Concurrent start during drain must not succeed */
    assert(pump.start(2, 3, 9) == XIAOTAI_ERR_BUSY);

    /* Release first downlink; stop(1) must drain and return OK */
    xiaotai_signal_give(&s_hold_release);
    assert(pthread_join(th1, NULL) == 0);
    assert(atomic_load(&st1.finished) && atomic_load(&st1.result) == XIAOTAI_OK);
    assert(atomic_load(&s_submit_calls) == submit_before + 1U);

    /* Admission is closed: further downlink frames on gen 1 never reach submit */
    atomic_store(&s_inject_down_audio, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    xiaotai_delay_ms(25);
    assert(atomic_load(&s_submit_calls) == submit_before + 1U);

    stop_rtc_and_drain(s, 1);
    expect_rtc(1, RTC(ENDED));
    expect_rtc(1, RTC(CLOSED));

    /* ---- Case 3b: stop(g) retries BUSY until in-flight take borrow drains ---- */
    assert(CS(rtc_start)(s, RTC(LISTEN), 2) == XIAOTAI_OK);
    expect_rtc(2, RTC(READY));
    assert(pump.start(2, 4, 10) == XIAOTAI_OK);
    atomic_store(&s_accept_inbound, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    expect_rtc(2, RTC(CONNECTED));

    atomic_store(&s_take_held_sink_result, -1);
    atomic_store(&s_hold_in_take, true);
    assert(xiaotai_signal_take(&s_hold_entered, 3000));

    unsigned submit_before_gen2 = atomic_load(&s_submit_calls);
    stop_thread_arg_t st2 = {.pump = pump, .gen = 2};
    pthread_t th2;
    assert(pthread_create(&th2, NULL, stop_thread_main, &st2) == 0);
    while (!atomic_load(&st2.started)) xiaotai_delay_ms(1);
    xiaotai_delay_ms(25);
    /* Must NOT have returned while uplink take borrow is still in flight */
    assert(!atomic_load(&st2.finished));

    /* Admission already sealed: downlink injected during drain MUST be rejected */
    atomic_store(&s_down_audio_stream, 4U);
    atomic_store(&s_inject_down_audio, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    xiaotai_delay_ms(20);
    assert(atomic_load(&s_submit_calls) == submit_before_gen2);

    /* Release held take: its late sink call must see sealed admission (INACTIVE) */
    xiaotai_signal_give(&s_hold_release);
    assert(pthread_join(th2, NULL) == 0);
    assert(atomic_load(&st2.finished) && atomic_load(&st2.result) == XIAOTAI_OK);
    assert(atomic_load(&s_take_held_sink_result) == (int)XIAOTAI_FRAME_INACTIVE);

    stop_rtc_and_drain(s, 2);
    expect_rtc(2, RTC(ENDED));
    expect_rtc(2, RTC(CLOSED));

    /* ---- Case 4: Stale generation rejections & RTC-first teardown order ---- */
    assert(pump.start(1, 3, 9) == XIAOTAI_ERR_INVALID_STATE);
    assert(pump.stop(1) == XIAOTAI_ERR_INVALID_STATE);
    assert(pump.start(2, 4, 10) == XIAOTAI_ERR_INVALID_STATE);
    assert(pump.stop(2) == XIAOTAI_ERR_INVALID_STATE);

    assert(CS(rtc_start)(s, RTC(LISTEN), 3) == XIAOTAI_OK);
    expect_rtc(3, RTC(READY));
    assert(pump.start(3, 5, 11) == XIAOTAI_OK);
    atomic_store(&s_accept_inbound, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    expect_rtc(3, RTC(CONNECTED));

    /* Stale / mismatched operations while gen 3 is active must not disturb gen 3 */
    assert(pump.start(2, 5, 11) == XIAOTAI_ERR_INVALID_STATE);
    assert(pump.stop(2) == XIAOTAI_ERR_INVALID_STATE);
    assert(pump.start(3, 5, 11) == XIAOTAI_ERR_INVALID_STATE);
    assert(pump.start(4, 5, 11) == XIAOTAI_ERR_BUSY);
    assert(pump.stop(4) == XIAOTAI_ERR_INVALID_STATE);

    atomic_store(&s_take_supply_audio, true);
    wait_u32(&s_sent_audio, 2U);
    assert(atomic_load(&s_last_sent_audio_stream) == 5U);

    /* Stop RTC BEFORE pump.stop(3) — pump.stop(3) must still cleanly drain and return OK */
    stop_rtc_and_drain(s, 3);
    expect_rtc(3, RTC(ENDED));
    expect_rtc(3, RTC(CLOSED));
    assert(pump.stop(3) == XIAOTAI_OK);
    assert(pump.stop(3) == XIAOTAI_ERR_INVALID_STATE);

    /* ---- Case 6: task_create failure cleanup & clean retry ---- */
    assert(CS(rtc_start)(s, RTC(LISTEN), 4) == XIAOTAI_OK);
    expect_rtc(4, RTC(READY));
    atomic_store(&s_fail_next_pump_task, true);
    assert(pump.start(4, 6, 12) == XIAOTAI_ERR_NO_MEM);
    atomic_store(&s_accept_inbound, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    expect_rtc(4, RTC(CONNECTED));
    unsigned submit_before_gen4 = atomic_load(&s_submit_calls);
    atomic_store(&s_down_audio_stream, 6U);
    atomic_store(&s_inject_down_audio, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    xiaotai_delay_ms(20);
    assert(atomic_load(&s_submit_calls) == submit_before_gen4);
    assert(pump.stop(4) == XIAOTAI_ERR_INVALID_STATE);
    uint64_t unbound_ticket = 0;
    assert(CS(rtc_hold_audio)(4, &unbound_ticket) == XIAOTAI_ERR_INVALID_STATE && unbound_ticket == 0U);

    /* A second task_create failure while already CONNECTED must also unbind
     * cleanly without leaving the RTC bridge stuck in BRIDGE_BOUND. */
    atomic_store(&s_fail_next_pump_task, true);
    assert(pump.start(4, 6, 12) == XIAOTAI_ERR_NO_MEM);
    atomic_store(&s_down_audio_stream, 6U);
    atomic_store(&s_inject_down_audio, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    xiaotai_delay_ms(20);
    assert(atomic_load(&s_submit_calls) == submit_before_gen4);
    assert(pump.stop(4) == XIAOTAI_ERR_INVALID_STATE);
    assert(CS(rtc_hold_audio)(4, &unbound_ticket) == XIAOTAI_ERR_INVALID_STATE && unbound_ticket == 0U);

    /* Retrying start(4) after rollback must succeed and restore full audio/video
     * uplink, downlink and hold/resume controls. */
    assert(pump.start(4, 6, 12) == XIAOTAI_OK);
    const unsigned sent_audio_before_g4 = atomic_load(&s_sent_audio);
    atomic_store(&s_take_supply_audio, true);
    wait_u32(&s_sent_audio, sent_audio_before_g4 + 1U);
    assert(atomic_load(&s_last_sent_audio_stream) == 6U);

    const unsigned submit_audio_before_g4 = atomic_load(&s_submit_audio);
    atomic_store(&s_down_audio_stream, 6U);
    atomic_store(&s_inject_down_audio, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    wait_u32(&s_submit_audio, submit_audio_before_g4 + 1U);
    assert(atomic_load(&s_last_submit_gen) == 4U);

    const unsigned submit_video_before_g4 = atomic_load(&s_submit_video);
    atomic_store(&s_down_video_stream, 12U);
    atomic_store(&s_inject_down_video, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    wait_u32(&s_submit_video, submit_video_before_g4 + 1U);
    assert(atomic_load(&s_last_submit_gen) == 4U);

    uint64_t retry_ticket = 0;
    assert(CS(rtc_hold_audio)(4, &retry_ticket) == XIAOTAI_OK && retry_ticket != 0U);
    assert(CS(rtc_resume_audio)(4, retry_ticket) == XIAOTAI_OK);
    assert(pump.stop(4) == XIAOTAI_OK);
    assert(pump.stop(4) == XIAOTAI_ERR_INVALID_STATE);
    assert(pump.start(4, 6, 12) == XIAOTAI_ERR_INVALID_STATE);
    stop_rtc_and_drain(s, 4);
    expect_rtc(4, RTC(ENDED));
    expect_rtc(4, RTC(CLOSED));

    /* ---- Case 7: Deterministic cross-generation double-stop ABA/TOCTOU isolation ---- */
    assert(CS(rtc_start)(s, RTC(LISTEN), 5) == XIAOTAI_OK);
    expect_rtc(5, RTC(READY));
    assert(pump.start(5, 7, 13) == XIAOTAI_OK);
    atomic_store(&s_accept_inbound, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    expect_rtc(5, RTC(CONNECTED));

    /* Thread A enters stop(5) and deterministically pauses before claiming stop ownership. */
    atomic_store(&s_aba_trap_gen, 5U);
    atomic_store(&s_aba_armed, true);
    stop_thread_arg_t st_aba = {.pump = pump, .gen = 5};
    pthread_t th_aba;
    assert(pthread_create(&th_aba, NULL, stop_thread_main, &st_aba) == 0);
    assert(xiaotai_signal_take(&s_aba_entered, 3000));

    /* While Thread A is paused inside stop(5), Thread B stops gen 5, switches RTC to gen 6,
     * and starts pump for gen 6 (RUNNING). */
    assert(pump.stop(5) == XIAOTAI_OK);
    stop_rtc_and_drain(s, 5);
    expect_rtc(5, RTC(ENDED));
    expect_rtc(5, RTC(CLOSED));

    assert(CS(rtc_start)(s, RTC(LISTEN), 6) == XIAOTAI_OK);
    expect_rtc(6, RTC(READY));
    assert(pump.start(6, 8, 14) == XIAOTAI_OK);
    atomic_store(&s_accept_inbound, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    expect_rtc(6, RTC(CONNECTED));

    /* Release stale Thread A: MUST return INVALID_STATE and MUST NOT stop gen 6! */
    xiaotai_signal_give(&s_aba_release);
    assert(pthread_join(th_aba, NULL) == 0);
    assert(atomic_load(&st_aba.finished));
    assert(atomic_load(&st_aba.result) == XIAOTAI_ERR_INVALID_STATE);

    /* Gen 6 uplink and downlink MUST remain completely healthy after stale stop(5) returns. */
    const unsigned sent_audio_before_g6 = atomic_load(&s_sent_audio);
    atomic_store(&s_take_supply_audio, true);
    wait_u32(&s_sent_audio, sent_audio_before_g6 + 1U);
    assert(atomic_load(&s_last_sent_audio_stream) == 8U);

    const unsigned submit_audio_before_g6 = atomic_load(&s_submit_audio);
    atomic_store(&s_down_audio_stream, 8U);
    atomic_store(&s_inject_down_audio, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    wait_u32(&s_submit_audio, submit_audio_before_g6 + 1U);
    assert(atomic_load(&s_last_submit_gen) == 6U);

    /* Normal stop(6) drains and closes gen 6 cleanly. */
    stop_with_backlog(6, false);
    assert(pump.stop(6) == XIAOTAI_ERR_INVALID_STATE);
    stop_rtc_and_drain(s, 6);
    expect_rtc(6, RTC(ENDED));
    expect_rtc(6, RTC(CLOSED));

    /* ---- Case 8: Concurrent multi-round cross-generation stress (no hooks) ---- */
    for (uint64_t g = 7U; g <= 12U; ++g) {
        const uint8_t a_stream = (uint8_t)(g + 10U);
        const uint8_t v_stream = (uint8_t)(g + 20U);
        assert(CS(rtc_start)(s, RTC(LISTEN), g) == XIAOTAI_OK);
        expect_rtc(g, RTC(READY));
        assert(pump.start(g, a_stream, v_stream) == XIAOTAI_OK);
        atomic_store(&s_accept_inbound, true);
        s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
        expect_rtc(g, RTC(CONNECTED));

        /* Race a stale stop(g - 1) and two concurrent stop(g) calls. */
        stop_thread_arg_t r_stale = {.pump = pump, .gen = g - 1U};
        stop_thread_arg_t r_cur1 = {.pump = pump, .gen = g};
        stop_thread_arg_t r_cur2 = {.pump = pump, .gen = g};
        pthread_t t_stale, t_cur1, t_cur2;
        assert(pthread_create(&t_stale, NULL, stop_thread_main, &r_stale) == 0);
        assert(pthread_create(&t_cur1, NULL, stop_thread_main, &r_cur1) == 0);
        assert(pthread_create(&t_cur2, NULL, stop_thread_main, &r_cur2) == 0);
        assert(pthread_join(t_stale, NULL) == 0);
        assert(pthread_join(t_cur1, NULL) == 0);
        assert(pthread_join(t_cur2, NULL) == 0);

        assert(atomic_load(&r_stale.result) == XIAOTAI_ERR_INVALID_STATE);
        const int res1 = atomic_load(&r_cur1.result);
        const int res2 = atomic_load(&r_cur2.result);
        const bool one_ok =
            (res1 == XIAOTAI_OK && (res2 == XIAOTAI_ERR_BUSY || res2 == XIAOTAI_ERR_INVALID_STATE)) ||
            (res2 == XIAOTAI_OK && (res1 == XIAOTAI_ERR_BUSY || res1 == XIAOTAI_ERR_INVALID_STATE));
        assert(one_ok);

        stop_rtc_and_drain(s, g);
        expect_rtc(g, RTC(ENDED));
        expect_rtc(g, RTC(CLOSED));
    }

    /* ---- Case 9: H5 live_view asymmetric audio (uplink 10, subscribed downlink 14) ---- */
    atomic_store(&s_sub_audio_calls, 0U);
    atomic_store(&s_sub_audio_err, (int)XIAOTAI_OK);
    assert(CS(rtc_start)(s, RTC(LISTEN), 13) == XIAOTAI_OK);
    expect_rtc(13, RTC(READY));
    assert(pump.start(13, 10, 11) == XIAOTAI_OK);
    atomic_store(&s_accept_inbound, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    expect_rtc(13, RTC(CONNECTED));

    /* Subscribe H5 downlink intercom stream 14 while uplink stays on stream 10. */
    assert(CS(rtc_subscribe_audio)(s, 13, 14, true) == XIAOTAI_OK);
    assert(atomic_load(&s_sub_audio_calls) == 1U);
    assert(atomic_load(&s_last_sub_audio_stream) == 14U && atomic_load(&s_last_sub_audio_on));

    /* Uplink audio MUST still go out on stream 10. */
    const unsigned sent_a_h5 = atomic_load(&s_sent_audio);
    atomic_store(&s_take_supply_audio, true);
    wait_u32(&s_sent_audio, sent_a_h5 + 1U);
    assert(atomic_load(&s_last_sent_audio_stream) == 10U);

    /* Downlink audio on subscribed stream 14 AND remote publisher streams (0, 10) MUST reach submit
     * in RTC_LISTEN mode once downlink audio is explicitly subscribed. */
    const unsigned sub_a_h5 = atomic_load(&s_submit_audio);
    atomic_store(&s_down_audio_stream, 14U);
    atomic_store(&s_inject_down_audio, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    wait_u32(&s_submit_audio, sub_a_h5 + 1U);
    assert(atomic_load(&s_last_submit_gen) == 13U);

    atomic_store(&s_down_audio_stream, 0U);
    atomic_store(&s_inject_down_audio, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    wait_u32(&s_submit_audio, sub_a_h5 + 2U);
    assert(atomic_load(&s_last_submit_gen) == 13U);

    atomic_store(&s_down_audio_stream, 10U);
    atomic_store(&s_inject_down_audio, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    wait_u32(&s_submit_audio, sub_a_h5 + 3U);
    assert(atomic_load(&s_last_submit_gen) == 13U);

    /* Unsubscribe stream 14: ALL streams (14, 10, 0) MUST immediately be dropped. */
    const unsigned sub_a_after_listen_ok = atomic_load(&s_submit_audio);
    assert(CS(rtc_subscribe_audio)(s, 13, 14, false) == XIAOTAI_OK);
    assert(atomic_load(&s_sub_audio_calls) == 2U);
    assert(atomic_load(&s_last_sub_audio_stream) == 14U && !atomic_load(&s_last_sub_audio_on));
    const uint8_t gated_streams[] = {14U, 10U, 0U};
    for (size_t i = 0; i < sizeof(gated_streams) / sizeof(gated_streams[0]); ++i) {
        atomic_store(&s_down_audio_stream, gated_streams[i]);
        atomic_store(&s_inject_down_audio, true);
        s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
        xiaotai_delay_ms(25U);
    }
    assert(atomic_load(&s_submit_audio) == sub_a_after_listen_ok);

    assert(pump.stop(13) == XIAOTAI_OK);
    stop_rtc_and_drain(s, 13);
    expect_rtc(13, RTC(ENDED));
    expect_rtc(13, RTC(CLOSED));

    /* Failed subscribe on gen 14 must gate ALL streams (14, 10, 0). */
    atomic_store(&s_sub_audio_calls, 0U);
    atomic_store(&s_sub_audio_err, (int)XIAOTAI_FAIL);
    assert(CS(rtc_start)(s, RTC(LISTEN), 14) == XIAOTAI_OK);
    expect_rtc(14, RTC(READY));
    assert(pump.start(14, 10, 11) == XIAOTAI_OK);
    atomic_store(&s_accept_inbound, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    expect_rtc(14, RTC(CONNECTED));
    assert(CS(rtc_subscribe_audio)(s, 14, 14, true) == XIAOTAI_FAIL);
    const unsigned sub_a_g14 = atomic_load(&s_submit_audio);
    for (size_t i = 0; i < sizeof(gated_streams) / sizeof(gated_streams[0]); ++i) {
        atomic_store(&s_down_audio_stream, gated_streams[i]);
        atomic_store(&s_inject_down_audio, true);
        s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
        xiaotai_delay_ms(25U);
    }
    assert(atomic_load(&s_submit_audio) == sub_a_g14);
    atomic_store(&s_sub_audio_err, (int)XIAOTAI_OK);
    assert(pump.stop(14) == XIAOTAI_OK);
    stop_rtc_and_drain(s, 14);
    expect_rtc(14, RTC(ENDED));
    expect_rtc(14, RTC(CLOSED));

    /* ---- Case 10: Zero misplay before subscribe 14 completes & after failed unsub ---- */
    atomic_store(&s_sub_audio_calls, 0U);
    atomic_store(&s_sub_audio_err, (int)XIAOTAI_OK);
    assert(CS(rtc_start)(s, RTC(LISTEN), 15) == XIAOTAI_OK);
    expect_rtc(15, RTC(READY));
    assert(pump.start(15, 10, 11) == XIAOTAI_OK);
    atomic_store(&s_accept_inbound, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    expect_rtc(15, RTC(CONNECTED));

    /* Inject streams 0, 10 & 14 while subscribe_audio(14, true) is in flight: ALL MUST be blocked. */
    const unsigned sub_a_g15 = atomic_load(&s_submit_audio);
    atomic_store(&s_inject_during_sub_audio, true);
    assert(CS(rtc_subscribe_audio)(s, 15, 14, true) == XIAOTAI_OK);
    assert(atomic_load(&s_submit_audio) == sub_a_g15);

    /* After subscribe 14 succeeds on RTC_LISTEN: streams 0, 10 and 14 all deliver. */
    atomic_store(&s_down_audio_stream, 0U);
    atomic_store(&s_inject_down_audio, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    wait_u32(&s_submit_audio, sub_a_g15 + 1U);

    atomic_store(&s_down_audio_stream, 10U);
    atomic_store(&s_inject_down_audio, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    wait_u32(&s_submit_audio, sub_a_g15 + 2U);

    atomic_store(&s_down_audio_stream, 14U);
    atomic_store(&s_inject_down_audio, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    wait_u32(&s_submit_audio, sub_a_g15 + 3U);
    assert(atomic_load(&s_last_submit_gen) == 15U);

    /* Even if backend unsubscribe returns error, ALL streams (14, 10, 0) MUST be sealed off. */
    const unsigned sub_a_after_unsub = atomic_load(&s_submit_audio);
    atomic_store(&s_sub_audio_err, (int)XIAOTAI_FAIL);
    assert(CS(rtc_subscribe_audio)(s, 15, 14, false) == XIAOTAI_FAIL);
    atomic_store(&s_sub_audio_err, (int)XIAOTAI_OK);
    for (size_t i = 0; i < sizeof(gated_streams) / sizeof(gated_streams[0]); ++i) {
        atomic_store(&s_down_audio_stream, gated_streams[i]);
        atomic_store(&s_inject_down_audio, true);
        s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
        xiaotai_delay_ms(25U);
    }
    assert(atomic_load(&s_submit_audio) == sub_a_after_unsub);

    assert(pump.stop(15) == XIAOTAI_OK);
    stop_rtc_and_drain(s, 15);
    expect_rtc(15, RTC(ENDED));
    expect_rtc(15, RTC(CLOSED));

    /* ---- Case 11: Immediate rtc_start inside RTC_CLOSED callback must NOT hit BUSY ---- */
    assert(xiaotai_signal_init(&s_relaunch_done) == XIAOTAI_OK);
    s_relaunch_session = s;
    assert(CS(rtc_start)(s, RTC(LISTEN), 16) == XIAOTAI_OK);
    expect_rtc(16, RTC(READY));
    atomic_store(&s_accept_inbound, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    expect_rtc(16, RTC(CONNECTED));

    atomic_store(&s_relaunch_result, (int)XIAOTAI_FAIL);
    atomic_store(&s_relaunch_next_gen, 17U);
    atomic_store(&s_relaunch_on_closed_gen, 16U);
    const xiaotai_err_t idle16 = CS(rtc_start)(s, RTC(IDLE), 16);
    assert(idle16 == XIAOTAI_OK || idle16 == XIAOTAI_ERR_BUSY);
    assert(xiaotai_signal_take(&s_relaunch_done, 3000));
    assert(atomic_load(&s_relaunch_result) == (int)XIAOTAI_OK);
    expect_rtc(16, RTC(ENDED));
    expect_rtc(16, RTC(CLOSED));
    expect_rtc(17, RTC(READY));
    stop_rtc_and_drain(s, 17);
    expect_rtc(17, RTC(ENDED));
    expect_rtc(17, RTC(CLOSED));
    xiaotai_signal_deinit(&s_relaunch_done);

    /* ---- Case 12: RTC_DIAL mode keeps strict exact stream_id filtering (zero regression) ---- */
    atomic_store(&s_sub_audio_calls, 0U);
    atomic_store(&s_sub_audio_err, (int)XIAOTAI_OK);
    xiaotai_cloud_service_access dial_access = {0};
    assert(CS(ai_access)(s, &dial_access) == XIAOTAI_OK);
    assert(CS(rtc_start)(s, RTC(DIAL), 18) == XIAOTAI_OK);
    expect_rtc(18, RTC(READY));
    assert(pump.start(18, 3, 9) == XIAOTAI_OK);
    assert(CS(rtc_connect)(s, 18, dial_access.ref) == XIAOTAI_OK);
    expect_rtc(18, RTC(CONNECTED));

    /* Explicit subscribe stream 14 in RTC_DIAL: ONLY stream 14 delivers; 0, 3, 10 are strictly dropped. */
    assert(CS(rtc_subscribe_audio)(s, 18, 14, true) == XIAOTAI_OK);
    const unsigned sub_a_dial = atomic_load(&s_submit_audio);
    const uint8_t dial_rejected[] = {0U, 3U, 10U};
    for (size_t i = 0; i < sizeof(dial_rejected) / sizeof(dial_rejected[0]); ++i) {
        atomic_store(&s_down_audio_stream, dial_rejected[i]);
        atomic_store(&s_inject_down_audio, true);
        s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
        xiaotai_delay_ms(25U);
    }
    assert(atomic_load(&s_submit_audio) == sub_a_dial);

    atomic_store(&s_down_audio_stream, 14U);
    atomic_store(&s_inject_down_audio, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    wait_u32(&s_submit_audio, sub_a_dial + 1U);
    assert(atomic_load(&s_last_submit_gen) == 18U);

    assert(CS(rtc_subscribe_audio)(s, 18, 14, false) == XIAOTAI_OK);
    atomic_store(&s_down_audio_stream, 14U);
    atomic_store(&s_inject_down_audio, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    xiaotai_delay_ms(25U);
    assert(atomic_load(&s_submit_audio) == sub_a_dial + 1U);

    atomic_store(&invalid_end, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    assert(xiaotai_signal_take(&s_hold_entered, 3000));
    uint64_t active_ticket;
    assert(!CS(rtc_hold_audio)(18, &active_ticket));
    assert(!CS(rtc_resume_audio)(18, active_ticket));
    check_silence_tail(18, false, false);
    check_silence_tail(18, false, true);
    atomic_store(&s_record_audio_fifo, true);
    atomic_store(&s_take_audio_again_cnt, 0);
    for (unsigned phase = 1; phase <= 2; ++phase) {
        uint64_t ticket;
        atomic_store(&pause_audio, phase);
        atomic_store(&s_take_audio_burst_rem, 1);
        assert(xiaotai_signal_take(&s_hold_entered, 3000));
        assert(!CS(rtc_hold_audio)(18, &ticket));
        if (phase == 1) {
            assert(CS(rtc_resume_audio)(18, ticket) == XIAOTAI_ERR_BUSY);
            xiaotai_signal_give(&s_hold_release);
            wait_u32(&s_take_audio_again_cnt, 1);
        }
        assert(!CS(rtc_resume_audio)(18, ticket));
        if (phase == 2) xiaotai_signal_give(&s_hold_release);
        /* A send can preempt the producer before it decrements the
         * fixture counter. Never overwrite that outstanding request. */
        const int64_t deadline = xiaotai_time_us() + 3000000LL;
        while (atomic_load(&s_take_audio_burst_rem)) {
            assert(xiaotai_time_us() < deadline);
            xiaotai_delay_ms(1);
        }
        produce_audio_burst(1);
        wait_u32(&s_fifo_count, 4 + phase);
        assert(s_fifo_ts[3 + phase] == 9400 + phase * 40);
    }
    atomic_store(&s_record_audio_fifo, false);
    stop_with_backlog(18, true);
    stop_rtc_and_drain(s, 18);
    expect_rtc(18, RTC(ENDED));
    expect_rtc(18, RTC(CLOSED));

    /* ---- Case 13: RTC_LISTEN remote audio subscription tracking, pause/resume & mismatch WARN ---- */
    assert(xiaotai_signal_init(&s_remote_sub_done) == XIAOTAI_OK);
    uint64_t pending = 77;
    atomic_store(&fail_owner, true);
    assert(CS(rtc_start)(s, RTC(LISTEN), 19) == XIAOTAI_ERR_NO_MEM);
    assert(CS(rtc_hold_audio)(19, &pending) == XIAOTAI_ERR_INVALID_STATE && pending == 77);
    atomic_store(&defer_owner, true);
    assert(CS(rtc_start)(s, RTC(LISTEN), 19) == XIAOTAI_OK);
    assert(pump.start(19, 10, 11) == XIAOTAI_OK);
    assert(!CS(rtc_hold_audio)(19, &pending));
    xiaotai_signal_give(&s_hold_release);
    expect_rtc(19, RTC(READY));
    atomic_store(&s_accept_inbound, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    expect_rtc(19, RTC(CONNECTED));
    atomic_store(&s_take_audio_again_cnt, 0);
    produce_audio_burst(1);
    assert(atomic_load(&s_take_audio_again_cnt) == 1);
    assert(!CS(rtc_resume_audio)(19, pending));

    /* Remote subscribe on matching stream 10 allows uplink audio. */
    const unsigned sent_before_sub = atomic_load(&s_sent_audio);
    atomic_store(&s_remote_audio_sub_stream, 10U);
    atomic_store(&s_remote_audio_sub_on, true);
    atomic_store(&s_inject_remote_audio_sub, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    assert(xiaotai_signal_take(&s_remote_sub_done, 3000));
    atomic_store(&s_take_supply_audio, true);
    wait_u32(&s_sent_audio, sent_before_sub + 1U);
    assert(atomic_load(&s_last_sent_audio_stream) == 10U);

    /* Explicit remote unsubscribe on stream 10 pauses uplink without ending RTC. */
    atomic_store(&s_remote_audio_sub_stream, 10U);
    atomic_store(&s_remote_audio_sub_on, false);
    atomic_store(&s_inject_remote_audio_sub, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    assert(xiaotai_signal_take(&s_remote_sub_done, 3000));
    const unsigned sent_paused = atomic_load(&s_sent_audio);
    atomic_store(&s_take_supply_audio, true);
    xiaotai_delay_ms(30U);
    assert(atomic_load(&s_sent_audio) == sent_paused);

    /* Remote re-subscribe on stream 10 resumes uplink seamlessly. */
    atomic_store(&s_remote_audio_sub_stream, 10U);
    atomic_store(&s_remote_audio_sub_on, true);
    atomic_store(&s_inject_remote_audio_sub, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    assert(xiaotai_signal_take(&s_remote_sub_done, 3000));
    atomic_store(&s_take_supply_audio, true);
    wait_u32(&s_sent_audio, sent_paused + 1U);
    assert(atomic_load(&s_last_sent_audio_stream) == 10U);

    /* Mismatched remote stream (7 != tx 10) emits WARN log. */
    FILE *warn_log = tmpfile();
    const int saved_err = dup(STDERR_FILENO);
    assert(warn_log && saved_err >= 0 && dup2(fileno(warn_log), STDERR_FILENO) >= 0);
    atomic_store(&s_remote_audio_sub_stream, 7U);
    atomic_store(&s_remote_audio_sub_on, true);
    atomic_store(&s_inject_remote_audio_sub, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    assert(xiaotai_signal_take(&s_remote_sub_done, 3000));
    assert(!fflush(stderr) && dup2(saved_err, STDERR_FILENO) >= 0);
    close(saved_err);
    rewind(warn_log);
    char warn_line[256];
    bool saw_mismatch = false;
    while (fgets(warn_line, sizeof warn_line, warn_log)) {
        if (strstr(warn_line, "remote audio subscription stream mismatch: remote=7 tx=10")) saw_mismatch = true;
    }
    fclose(warn_log);
    assert(saw_mismatch);

    assert(!CS(rtc_hold_audio)(19, &pending));
    assert(pump.stop(19) == XIAOTAI_OK);
    stop_rtc_and_drain(s, 19);
    expect_rtc(19, RTC(ENDED));
    expect_rtc(19, RTC(CLOSED));
    xiaotai_signal_deinit(&s_remote_sub_done);

    /* Same low word as 19 after wrap. A stale stop cannot seal the new run.
     * A queued request expires without polling and releases its control slot. */
    const uint64_t next = (UINT64_C(1) << 32) + 19;
    atomic_store(&s_aba_trap_gen, 19U);
    atomic_store(&s_aba_armed, true);
    stop_thread_arg_t stale = {.pump = pump, .gen = 19};
    assert(!pthread_create(&th_aba, NULL, stop_thread_main, &stale));
    assert(xiaotai_signal_take(&s_aba_entered, 3000));
    assert(CS(rtc_start)(s, RTC(LISTEN), next) == XIAOTAI_OK);
    expect_rtc(next, RTC(READY));
    assert(pump.start(next, 10, 11) == XIAOTAI_OK);
    xiaotai_signal_give(&s_aba_release);
    assert(!pthread_join(th_aba, NULL));
    assert(atomic_load(&stale.result) == XIAOTAI_ERR_INVALID_STATE);
    atomic_store(&s_accept_inbound, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    expect_rtc(next, RTC(CONNECTED));
    assert(CS(rtc_resume_audio)(19, pending) == XIAOTAI_ERR_INVALID_STATE);
    atomic_store(&hold_poll, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    assert(xiaotai_signal_take(&s_hold_entered, 3000));
    const int64_t started_us = xiaotai_time_us();
    waiting_control = true;
    assert(CS(rtc_subscribe_audio)(s, next, 10, true) == XIAOTAI_ERR_TIMEOUT);
    waiting_control = false;
    const int64_t elapsed = xiaotai_time_us() - started_us;
    assert(elapsed >= 1900000 && elapsed < 3500000);
    xiaotai_signal_give(&s_hold_release);
    assert(CS(rtc_subscribe_audio)(s, next, 10, true) == XIAOTAI_OK);
    assert(pump.stop(next) == XIAOTAI_OK);
    stop_rtc_and_drain(s, next);
    expect_rtc(next, RTC(ENDED));
    expect_rtc(next, RTC(CLOSED));

    /* ---- Case 14: Audio uplink ring absorbs bursts during video TX stall,
     *               preserves FIFO across wrap-around, signals AGAIN when full,
     *               and drains cleanly on stop with zero stale packets on next gen. ---- */
    const uint64_t g_ring = next + 1U;
    assert(CS(rtc_start)(s, RTC(LISTEN), g_ring) == XIAOTAI_OK);
    expect_rtc(g_ring, RTC(READY));
    assert(pump.start(g_ring, 10, 11) == XIAOTAI_OK);
    atomic_store(&s_accept_inbound, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    expect_rtc(g_ring, RTC(CONNECTED));

    atomic_store(&s_record_audio_fifo, true);
    atomic_store(&s_fifo_count, 0U);
    atomic_store(&s_take_audio_burst_seq, 0U);
    atomic_store(&s_take_audio_again_cnt, 0U);

    /* Stall cloud_rtc inside video send, then push 9 audio packets (8 fit in ring, 9th hits AGAIN). */
    const unsigned vid_before_ring = atomic_load(&s_sent_video);
    atomic_store(&s_hold_video_send, true);
    atomic_store(&s_take_supply_video_idr, true);
    assert(xiaotai_signal_take(&s_video_send_entered, 3000));

    produce_audio_burst(9U);
    /* Exactly 8 packets accepted into the ring while video send is blocked, 0 sent yet. */
    assert(atomic_load(&s_take_audio_again_cnt) == 1U);
    assert(atomic_load(&s_fifo_count) == 0U);

    /* Drain the first eight. The ninth was dropped and must never be retried. */
    xiaotai_signal_give(&s_video_send_release);
    wait_u32(&s_sent_video, vid_before_ring + 1U);
    wait_u32(&s_fifo_count, 8U);
    for (unsigned i = 0; i < 8U; ++i) {
        assert(s_fifo_ts[i] == 9000U + i * 20U);
        assert(s_fifo_byte[i] == (uint8_t)(0x40U + (i & 0x3FU)));
    }

    produce_audio_burst(1U);
    wait_u32(&s_fifo_count, 9U);
    assert(s_fifo_ts[8] == 9000U + 9U * 20U && s_fifo_byte[8] == 0x49U);

    /* Second burst of 6 packets across ring wrap-around while video send stalls again. */
    atomic_store(&s_hold_video_send, true);
    atomic_store(&s_take_supply_video_delta, true);
    assert(xiaotai_signal_take(&s_video_send_entered, 3000));
    produce_audio_burst(6U);
    xiaotai_signal_give(&s_video_send_release);
    wait_u32(&s_sent_video, vid_before_ring + 2U);
    wait_u32(&s_fifo_count, 15U);
    for (unsigned i = 9U; i < 15U; ++i) {
        const unsigned seq = i + 1U;
        assert(s_fifo_ts[i] == 9000U + seq * 20U);
        assert(s_fifo_byte[i] == (uint8_t)(0x40U + seq));
    }

    /* Hangup closes capture before stopping the pump. Allow the blocked
     * video send to finish during media teardown, before any RTC stop.
     * Use the next owner poll as a barrier, not a sleep. */
    atomic_store(&s_hold_video_send, true);
    atomic_store(&s_take_supply_video_delta, true);
    assert(xiaotai_signal_take(&s_video_send_entered, 3000));
    produce_audio_burst(8U);
    uint64_t hangup;
    unsigned checks = atomic_load(&held_checks);
    assert(!CS(rtc_hold_audio)(g_ring, &hangup));
    assert(atomic_load(&held_checks) == checks + 1);
    assert(!CS(rtc_resume_audio)(g_ring, hangup));
    atomic_store(&hold_poll, true);
    xiaotai_signal_give(&s_video_send_release);
    assert(xiaotai_signal_take(&s_hold_entered, 3000));
    assert(atomic_load(&s_fifo_count) == 15U);
    xiaotai_signal_give(&s_hold_release);

    /* Queue 4 audio packets while stalled, then tear down: seal() must discard all 4 cleanly. */
    atomic_store(&s_hold_video_send, true);
    atomic_store(&s_take_supply_video_delta, true);
    assert(xiaotai_signal_take(&s_video_send_entered, 3000));
    produce_audio_burst(4U);
    assert(pump.stop(g_ring) == XIAOTAI_OK);
    assert(CS(rtc_start)(s, RTC(IDLE), g_ring) == XIAOTAI_ERR_BUSY);
    xiaotai_signal_give(&s_video_send_release);
    stop_rtc_and_drain(s, g_ring);
    expect_rtc(g_ring, RTC(ENDED));
    expect_rtc(g_ring, RTC(CLOSED));
    assert(atomic_load(&s_fifo_count) == 15U);

    /* Next generation starts with a clean empty ring (no stale audio from g_ring). */
    const uint64_t g_clean = g_ring + 1U;
    assert(CS(rtc_start)(s, RTC(LISTEN), g_clean) == XIAOTAI_OK);
    expect_rtc(g_clean, RTC(READY));
    assert(pump.start(g_clean, 10, 11) == XIAOTAI_OK);
    atomic_store(&s_accept_inbound, true);
    s_rtc_cfg.wake(s_rtc_cfg.wake_ctx);
    expect_rtc(g_clean, RTC(CONNECTED));
    atomic_store(&s_take_audio_burst_seq, 50U);
    produce_audio_burst(1U);
    wait_u32(&s_fifo_count, 16U);
    assert(s_fifo_ts[15] == 9000U + 50U * 20U && s_fifo_byte[15] == (uint8_t)(0x40U + (50U & 0x3FU)));
    check_silence_tail(g_clean, true, false);
    check_silence_tail(g_clean, true, true);
    /* A blocked send owns one frame. Destroy seals the gate immediately,
     * even while the owner cannot run the deferred teardown. */
    atomic_store(&s_record_audio_fifo, true);
    atomic_store(&s_block_audio, true);
    produce_audio_burst(1);
    assert(xiaotai_signal_take(&s_hold_entered, 3000));
    produce_audio_burst(8);
    uint64_t blocked;
    assert(!CS(rtc_hold_audio)(g_clean, &blocked));
    assert(CS(session_destroy)(&s) == XIAOTAI_ERR_BUSY && s);
    assert(CS(rtc_resume_audio)(g_clean, blocked) == XIAOTAI_ERR_INVALID_STATE);
    assert(CS(rtc_hold_audio)(g_clean, &blocked) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_signal_give(&s_hold_release);
    assert(pump.stop(g_clean) == XIAOTAI_OK);
    expect_rtc(g_clean, RTC(ENDED));
    expect_rtc(g_clean, RTC(CLOSED));

    assert(atomic_load(&s_fifo_count) == 5U && s_fifo_byte[4] == 0x55);
#ifdef AUDIO_ONLY_REPLAY
cleanup:
#endif
    while (CS(session_destroy)(&s) == XIAOTAI_ERR_BUSY) xiaotai_delay_ms(1);
    assert(!s);
    xiaotai_http_host_set_responder(NULL, NULL, false);
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&s_rtc_ev_sig);
    xiaotai_signal_deinit(&s_sent_sig);
    xiaotai_signal_deinit(&s_submit_sig);
    xiaotai_signal_deinit(&s_hold_entered);
    xiaotai_signal_deinit(&s_hold_release);
    xiaotai_signal_deinit(&s_owner_check_done);
    xiaotai_signal_deinit(&s_aba_entered);
    xiaotai_signal_deinit(&s_aba_release);
    xiaotai_signal_deinit(&s_video_send_entered);
    xiaotai_signal_deinit(&s_video_send_release);
    assert(atomic_load(&s_live_pump_task_creates) > 0U);
    assert(atomic_load(&s_cloud_rtc_task_creates) > 0U);
    assert(atomic_load(&s_cloud_renew_task_creates) > 0U);
    printf("net_live_pump: PASS\n");
    return 0;
}
