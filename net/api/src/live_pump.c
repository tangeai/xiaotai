// SPDX-License-Identifier: MIT
#include "feature_defaults.h"
#include "xiaotai/net_api_live.h"
#include "xiaotai/cloud_media_bridge.h"
#include "xiaotai/media_frame.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/os.h"
#include "cloud_rtc_internal.h"

#include <stdbool.h>
#include <stdint.h>

typedef xiaotai_err_t (*live_pump_get_fn)(xiaotai_live_pump_t *);
_Static_assert(_Generic(&xiaotai_net_live_pump_get, live_pump_get_fn: 1, default: 0),
               "xiaotai_net_live_pump_get signature mismatch");

enum {
    PUMP_IDLE = 0,
    PUMP_STARTING,
    PUMP_RUNNING,
    PUMP_STOPPING,
};

#define ADMIT_CLOSED (1u << 31)
#define LIVE_PUMP_TASK_STACK_BYTES 6144U
#define LIVE_PUMP_TASK_PRIORITY 6U

static struct {
    xiaotai_critical_t ctrl_lock;
    atomic_int state;
    /* Written under ctrl_lock before admission opens, immutable until
     * every pin and the worker have joined. No wide atomic on the frame path. */
    uint64_t active_gen;
    uint64_t highest_gen;
    atomic_uint down_pins;
    atomic_uint up_pins;
    atomic_uint worker_id_pins;
    atomic_bool worker_stop;
    atomic_bool worker_done;
    CloudLiveUplink rtc_uplink;
    xiaotai_task_t worker_task;
    xiaotai_task_t worker_self;
    xiaotai_signal_t wake, drained;
} s_pump = {
    .down_pins = ADMIT_CLOSED,
    .up_pins = ADMIT_CLOSED,
    .worker_id_pins = ADMIT_CLOSED,
};

static void live_pump_ctrl_lock(void)
{
    xiaotai_critical_enter(&s_pump.ctrl_lock);
}

static void live_pump_ctrl_unlock(void)
{
    xiaotai_critical_exit(&s_pump.ctrl_lock);
}

/* Both signals have the lifetime of the singleton, including late notifications. */
static void live_pump_wake(void)
{
    xiaotai_signal_give(&s_pump.wake);
}

static void unpin(atomic_uint *pins, xiaotai_signal_t *signal)
{
    if (atomic_fetch_sub(pins, 1U) == ADMIT_CLOSED + 1U)
        xiaotai_signal_give(signal);
}

static bool live_pump_is_worker_thread(void)
{
    unsigned old = atomic_load(&s_pump.worker_id_pins);
    do {
        if (old & ADMIT_CLOSED)
            return false;
    } while (!atomic_compare_exchange_weak(&s_pump.worker_id_pins, &old, old + 1U));
    const bool is_self = xiaotai_task_is_current(&s_pump.worker_self);
    unpin(&s_pump.worker_id_pins, &s_pump.wake);
    return is_self;
}

static xiaotai_frame_result_t live_pump_downlink(uint64_t generation,
                                                 const xiaotai_media_frame_t *frame)
{
    if (!generation || !frame)
        return XIAOTAI_FRAME_INVALID;
    unsigned old = atomic_load(&s_pump.down_pins);
    do {
        if (old & ADMIT_CLOSED)
            return XIAOTAI_FRAME_INACTIVE;
    } while (!atomic_compare_exchange_weak(&s_pump.down_pins, &old, old + 1U));

    xiaotai_frame_result_t res = XIAOTAI_FRAME_INACTIVE;
    if (generation == s_pump.active_gen) {
        res = xiaotai_media_submit(generation, frame);
    }

    unpin(&s_pump.down_pins, &s_pump.drained);
    return res;
}

static xiaotai_frame_result_t live_pump_uplink(uint64_t generation,
                                               const xiaotai_media_frame_t *frame)
{
    if (!generation || !frame)
        return XIAOTAI_FRAME_INVALID;
    unsigned old = atomic_load(&s_pump.up_pins);
    do {
        if (old & ADMIT_CLOSED)
            return XIAOTAI_FRAME_INACTIVE;
    } while (!atomic_compare_exchange_weak(&s_pump.up_pins, &old, old + 1U));

    xiaotai_frame_result_t res = XIAOTAI_FRAME_INACTIVE;
    const xiaotai_frame_sink_t sink = s_pump.rtc_uplink.submit;
    if (sink && generation == s_pump.active_gen &&
        !atomic_load(&s_pump.worker_stop) && !cloud_rtc_live_is_owner_thread()) {
        res = sink(generation, frame);
    }

    unpin(&s_pump.up_pins, &s_pump.drained);
    return res;
}

static void live_pump_worker(void *arg)
{
    (void)arg;
    const uint64_t g = s_pump.active_gen;
    if (xiaotai_task_borrow_current(&s_pump.worker_self) == XIAOTAI_OK) {
        atomic_store(&s_pump.worker_id_pins, 0U);
    }

    while (!atomic_load(&s_pump.worker_stop)) {
        if (atomic_load(&s_pump.state) == PUMP_STARTING) {
            xiaotai_signal_take(&s_pump.wake, 5U);
            continue;
        }
        if (cloud_rtc_live_is_stopping(g)) {
            xiaotai_signal_take(&s_pump.wake, 20U);
            continue;
        }
        if (!cloud_rtc_live_is_connected(g)) {
            xiaotai_signal_take(&s_pump.wake, 10U);
            continue;
        }
        if (atomic_load(&s_pump.worker_stop) || (atomic_load(&s_pump.up_pins) & ADMIT_CLOSED)) {
            break;
        }
        const xiaotai_frame_result_t audio_res =
            xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, live_pump_uplink);
        if (atomic_load(&s_pump.worker_stop) || (atomic_load(&s_pump.up_pins) & ADMIT_CLOSED)) {
            break;
        }
#if CLOUD_VIDEO
        const xiaotai_frame_result_t video_res =
            xiaotai_media_take(g, XIAOTAI_FRAME_VIDEO, live_pump_uplink);
        if (audio_res == XIAOTAI_FRAME_OK || video_res == XIAOTAI_FRAME_OK) {
            continue;
        }
#else
        if (audio_res == XIAOTAI_FRAME_OK)
            continue;
#endif
        xiaotai_signal_take(&s_pump.wake, 2U);
    }

    atomic_fetch_or(&s_pump.worker_id_pins, ADMIT_CLOSED);
    while (atomic_load(&s_pump.worker_id_pins) != ADMIT_CLOSED) {
        (void)xiaotai_signal_take(&s_pump.wake, XIAOTAI_WAIT_FOREVER);
    }
    atomic_store(&s_pump.worker_done, true);
    xiaotai_signal_give(&s_pump.drained);
    xiaotai_task_exit();
}

static xiaotai_err_t live_pump_try_drain(void)
{
    if (atomic_load(&s_pump.down_pins) != ADMIT_CLOSED ||
        atomic_load(&s_pump.up_pins) != ADMIT_CLOSED ||
        !atomic_load(&s_pump.worker_done)) {
        return XIAOTAI_ERR_BUSY;
    }
    return XIAOTAI_OK;
}

static void live_pump_release_wake(void)
{
    cloud_rtc_live_set_notify(NULL);
}

static void live_pump_reset_idle(void)
{
    live_pump_ctrl_lock();
    s_pump.active_gen = 0U;
    atomic_store(&s_pump.state, PUMP_IDLE);
    live_pump_ctrl_unlock();
}

/* Exporting callbacks is stateless. Only the first start constructs the
 * process-lifetime signals. Concurrent starts may report BUSY as usual. */
static atomic_int s_init;
enum { INIT_EMPTY, INIT_RUNNING, INIT_READY };

static xiaotai_err_t ensure_pump_ready(void)
{
    int expected = INIT_EMPTY;
    if (atomic_compare_exchange_strong(&s_init, &expected, INIT_RUNNING)) {
        xiaotai_err_t err = xiaotai_signal_init(&s_pump.wake);
        if (!err) {
            err = xiaotai_signal_init(&s_pump.drained);
            if (err) xiaotai_signal_deinit(&s_pump.wake);
        }
        if (err) {
            atomic_store(&s_init, INIT_EMPTY);
            return err;
        }
        xiaotai_critical_init(&s_pump.ctrl_lock);
        atomic_store(&s_init, INIT_READY);
    } else if (expected != INIT_READY) {
        return XIAOTAI_ERR_BUSY;
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t live_pump_start(uint64_t g, uint8_t audio_stream, uint8_t video_stream)
{
    if (!g)
        return XIAOTAI_ERR_INVALID_ARG;
    if (cloud_rtc_live_is_owner_thread() || live_pump_is_worker_thread())
        return XIAOTAI_ERR_INVALID_STATE;

    xiaotai_err_t gate_err = ensure_pump_ready();
    if (gate_err) return gate_err;
    live_pump_ctrl_lock();
    const int st = atomic_load(&s_pump.state);
    const uint64_t cur = s_pump.active_gen;
    const uint64_t hi = s_pump.highest_gen;
    if (st == PUMP_IDLE) {
        if (g <= hi) {
            gate_err = XIAOTAI_ERR_INVALID_STATE;
        } else {
            s_pump.active_gen = g;
            atomic_store(&s_pump.worker_stop, false);
            atomic_store(&s_pump.worker_done, false);
            atomic_store(&s_pump.down_pins, ADMIT_CLOSED);
            atomic_store(&s_pump.up_pins, ADMIT_CLOSED);
            atomic_store(&s_pump.worker_id_pins, ADMIT_CLOSED);
            s_pump.rtc_uplink = (CloudLiveUplink){.submit = NULL};
            atomic_store(&s_pump.state, PUMP_STARTING);
        }
    } else if ((cur != 0U && g <= cur) || (hi != 0U && g <= hi)) {
        gate_err = XIAOTAI_ERR_INVALID_STATE;
    } else {
        gate_err = XIAOTAI_ERR_BUSY;
    }
    live_pump_ctrl_unlock();
    if (gate_err != XIAOTAI_OK)
        return gate_err;

    const xiaotai_cloud_media_bridge_options opt = {
        .audio_stream = audio_stream,
        .video_stream = video_stream,
        .downlink = live_pump_downlink,
    };
    CloudLiveUplink uplink = {.submit = NULL};
    xiaotai_err_t err = cloud_rtc_live_bind(g, &opt, &uplink);
    if (err != XIAOTAI_OK) {
        live_pump_reset_idle();
        return err;
    }

    s_pump.rtc_uplink = uplink;
    cloud_rtc_live_set_notify(live_pump_wake);

    const xiaotai_task_config_t cfg = {
        .name = "live_pump",
        .entry = live_pump_worker,
        .arg = NULL,
        .stack_bytes = LIVE_PUMP_TASK_STACK_BYTES,
        .stack = XIAOTAI_MEM_BULK,
        .priority = LIVE_PUMP_TASK_PRIORITY,
        .core = XIAOTAI_CORE_ANY,
    };
    err = xiaotai_task_create(&cfg, &s_pump.worker_task);
    if (err != XIAOTAI_OK) {
        live_pump_release_wake();
        cloud_rtc_live_unbind(g);
        s_pump.rtc_uplink = (CloudLiveUplink){.submit = NULL};
        live_pump_reset_idle();
        return err;
    }

    live_pump_ctrl_lock();
    s_pump.highest_gen = g;
    atomic_store(&s_pump.up_pins, 0U);
    atomic_store(&s_pump.down_pins, 0U);
    atomic_store(&s_pump.state, PUMP_RUNNING);
    live_pump_ctrl_unlock();
    live_pump_wake();
    return XIAOTAI_OK;
}

static xiaotai_err_t live_pump_stop(uint64_t g)
{
    if (!g)
        return XIAOTAI_ERR_INVALID_ARG;
    if (cloud_rtc_live_is_owner_thread() || live_pump_is_worker_thread())
        return XIAOTAI_ERR_INVALID_STATE;

#ifdef LIVE_PUMP_INTERLEAVING_TEST
    extern void live_pump_test_stop_window(uint64_t gen);
    live_pump_test_stop_window(g);
#endif

    if (atomic_load(&s_init) != INIT_READY) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_err_t gate_err = XIAOTAI_OK;
    live_pump_ctrl_lock();
    const int st = atomic_load(&s_pump.state);
    const uint64_t cur = s_pump.active_gen;
    if (st == PUMP_IDLE || cur != g) {
        gate_err = XIAOTAI_ERR_INVALID_STATE;
    } else if (st == PUMP_STARTING || st == PUMP_STOPPING) {
        gate_err = XIAOTAI_ERR_BUSY;
    } else {
        /* Atomically claim stop ownership for generation g and seal admission
         * before releasing ctrl_lock so a delayed stale stop(g) can never ABA
         * into stopping a later generation g+1. */
        atomic_store(&s_pump.state, PUMP_STOPPING);
        atomic_fetch_or(&s_pump.down_pins, ADMIT_CLOSED);
        atomic_fetch_or(&s_pump.up_pins, ADMIT_CLOSED);
        atomic_store(&s_pump.worker_stop, true);
    }
    live_pump_ctrl_unlock();
    if (gate_err != XIAOTAI_OK)
        return gate_err;

    s_pump.rtc_uplink.retire_audio(g);
    live_pump_wake();

    /* Retry while BUSY until all in-flight borrows, callbacks and worker exit drain. */
    while (live_pump_try_drain() == XIAOTAI_ERR_BUSY) {
        (void)xiaotai_signal_take(&s_pump.drained, XIAOTAI_WAIT_FOREVER);
    }

    live_pump_release_wake();
    s_pump.rtc_uplink = (CloudLiveUplink){.submit = NULL};
    live_pump_reset_idle();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_net_live_pump_get(xiaotai_live_pump_t *out)
{
    if (!out)
        return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_live_pump_t local = {
        .start = live_pump_start,
        .stop = live_pump_stop,
    };
    *out = local;
    return XIAOTAI_OK;
}
