// SPDX-License-Identifier: MIT
/* Deterministic arbitration with the real local owner/worker handoff.
 * A delayed or stale event cannot retire a different camera. */
#include "live_session_internal.h"

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
#include "live_watch.h"
#include "local.h"
#include "xiaotai/port/mem.h"
#include <stdlib.h>
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

static live_sess_rt_t session;
live_sess_rt_t *live_sess_rt(void) { return &session; }

static live_state_t state;
live_variant_t g_live_variant;
static bool locked, queued, active, deny, web, fail, cancel, refuse;
static uint64_t hardware, last, seen;
static live_watch_config_t config = {.camera = true, .threshold = 850000, .samples = 48000, .holdoff = 30000};
static live_watch_status_t status;
static xiaotai_lease_key_t current;
static uint32_t mask;
static unsigned closed, returned;
static int64_t now = 10;
live_state_t *live_state_ptr(void)
{
    return &state;
}
void live_lock_acquire(void)
{
    assert(!locked);
    locked = true;
}
void live_lock_release(void)
{
    assert(locked);
    locked = false;
}
int64_t __wrap_xiaotai_time_us(void)
{
    return now;
}
uint64_t live_alloc_gen_locked(void)
{
    return ++state.next_gen;
}
uint64_t live_alloc_rtc_gen_locked(uint64_t floor)
{
    assert(floor >= state.next_rtc_gen);
    return ++state.next_rtc_gen;
}
static unsigned ticks;
#define CHECK_GUIDE(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); abort(); } } while (0)
static bool full;
static xiaotai_timer_fn_t retry_fn;
xiaotai_err_t xiaotai_timer_start(uint32_t ms, xiaotai_timer_fn_t fn, void *ctx, uint32_t *id)
{
    CHECK_GUIDE(!locked && ms && fn && !ctx && !retry_fn);
    retry_fn = fn;
    *id = 99;
    return XIAOTAI_OK;
}
void xiaotai_timer_cancel(uint32_t id)
{
    CHECK_GUIDE(!locked && id == 99 && retry_fn);
    retry_fn = NULL;
}
void live_local_tick(void)
{
    assert(!locked);
    ++ticks;
    g_live_variant.local_tick_pending = !full;
}
#ifdef TEST_CALL_RING
static xiaotai_ui_snapshot_t snap;
static uint64_t prompt;
const xiaotai_ui_snapshot_t *live_snap_locked(void) { return &snap; }
const xiaotai_live_media_ops_t *live_media_ops(void) { return &g_live_variant.media_ops; }
static xiaotai_media_status_t start_ring(uint64_t gen, uint32_t id, const xiaotai_media_prompt_options_t *opts)
{
    assert(!locked && !queued && !hardware && !current.id && !prompt);
    assert(gen && id == XIAOTAI_MEDIA_PROMPT_RINGTONE && opts && !opts->repeat_count);
    prompt = gen;
    return XIAOTAI_MEDIA_OK;
}
static xiaotai_media_status_t stop_ring(uint64_t gen)
{
    assert(prompt && gen == prompt);
    prompt = 0;
    return XIAOTAI_MEDIA_OK;
}
#else
/* The standalone firmware replay links only the watch controller. */
void live_ring_start_owner(void) { assert(!locked && !hardware && !current.id); }
#endif
bool live_observation_busy_locked(void)
{
    assert(locked);
    return web;
}
void live_watch_resume_owner(uint64_t gen, bool inbound)
{
    assert(!locked && !hardware && !current.id && inbound && gen == state.fg_rtc_gen);
    web = true;
}
void live_sess_lease_release_owner(live_lease_t *lease)
{
    assert(!locked && !hardware && !queued && lease->active && lease->key.id == current.id);
    ++returned;
    *lease = (live_lease_t){0};
    current = (xiaotai_lease_key_t){0};
}
xiaotai_err_t xiaotai_lease_request(const xiaotai_lease_request_t *r, xiaotai_lease_key_t *key)
{
    assert(!locked && !current.id && !r->may_preempt);
    if (deny) return XIAOTAI_ERR_BUSY;
    current = (xiaotai_lease_key_t){.id = ++seen, .generation = r->generation};
    mask = r->resources;
    *key = current;
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_lease_snapshot(xiaotai_lease_key_t key, xiaotai_lease_snapshot_t *s)
{
    assert(key.id == current.id && key.generation == current.generation);
    *s = (xiaotai_lease_snapshot_t){.held = mask, .returning = cancel ? mask : 0};
    return XIAOTAI_OK;
}
xiaotai_err_t live_sess_enqueue_ai_io(const live_ai_io_op_t *op)
{
    assert(!locked && !queued && op->kind == LIVE_LOCAL_MEDIA);
    if (refuse) return XIAOTAI_ERR_BUSY;
    queued = true;
    return XIAOTAI_OK;
}
static void complete(void)
{
    assert(queued);
    queued = false;
    live_watch_worker();
}
static void tick(void)
{
    g_live_variant.local_tick_pending = false;
    live_watch_tick_owner(&config, &status);
}
static bool speech_ready;
static unsigned retirements, fences;
static xiaotai_media_status_t fence_prompt(uint64_t id)
{
    CHECK_GUIDE(!locked && !current.id && !queued && id == 23 && retirements);
    /* A cancelled ticket still owns its slot until the media fence succeeds. */
    return ++fences == 1 ? XIAOTAI_MEDIA_BUSY : XIAOTAI_MEDIA_OK;
}
static xiaotai_err_t retire_prompt(uint8_t action, uint64_t id, void *ctx)
{
    CHECK_GUIDE(!locked && !current.id && !queued && ctx == &state);
    CHECK_GUIDE(action == XIAOTAI_LIVE_GUIDE_CANCEL && id == 23);
    ++retirements;
    return XIAOTAI_OK;
}

bool live_sound_playback_owner(void)
{
    return speech_ready;
}
bool live_sound_take_owner(uint8_t **wav, size_t *size)
{
    (void)wav;
    (void)size;
    assert(0);
    return false;
}
bool live_sound_valid_owner(void)
{
    return false;
}
void live_sound_submit_owner(const xiaotai_media_local_clip_t *clip)
{
    (void)clip;
    assert(0);
}
void live_sound_done_owner(xiaotai_err_t err)
{
    (void)err;
    assert(0);
}
void xiaotai_live_wipe(void *p, size_t n)
{
    memset(p, 0, n);
}
xiaotai_media_status_t xiaotai_media_prepare(uint64_t g, const xiaotai_media_config_t *cfg)
{
    assert(!locked && !hardware && g > last && g == current.generation);
    assert(!cfg->transmit && !cfg->decode_audio && !cfg->down_video && !cfg->playback);
    assert(cfg->capture && !cfg->video);
    last = hardware = g;
    return XIAOTAI_MEDIA_OK;
}
xiaotai_media_status_t xiaotai_media_enable_local(uint64_t g, const xiaotai_media_local_options_t *o)
{
    assert(g == hardware && o->flags == (XIAOTAI_MEDIA_LOCAL_CLIPS | XIAOTAI_MEDIA_LOCAL_SCORES));
    assert(o->max_samples == config.samples && o->threshold_ppm == config.threshold);
    return XIAOTAI_MEDIA_OK;
}
xiaotai_media_status_t xiaotai_media_set_inputs(uint64_t g, bool mute, xiaotai_media_camera_gate_t gate)
{
    assert(g == hardware && !mute && gate == XIAOTAI_MEDIA_CAMERA_OBSERVE);
    return XIAOTAI_MEDIA_OK;
}
xiaotai_media_status_t xiaotai_media_start(uint64_t g)
{
    assert(hardware == g && !active);
    active = !fail;
    return fail ? XIAOTAI_MEDIA_IO : XIAOTAI_MEDIA_OK;
}
xiaotai_media_status_t xiaotai_media_stop(uint64_t g, uint32_t drain)
{
    assert(!locked && g == hardware && !drain);
    hardware = 0;
    active = false;
    ++closed;
    return XIAOTAI_MEDIA_OK;
}
xiaotai_media_status_t xiaotai_media_get_local_status(uint64_t g, xiaotai_media_local_status_t *s)
{
    assert(hardware == g && active);
    *s = (xiaotai_media_local_status_t){.generation = g};
    return XIAOTAI_MEDIA_OK;
}
xiaotai_media_status_t xiaotai_media_take_local_clip(uint64_t g, xiaotai_media_local_clip_t *c)
{
    (void)g;
    (void)c;
    assert(0);
    return XIAOTAI_MEDIA_INVALID;
}
xiaotai_media_status_t xiaotai_media_return_local_clip(uint64_t g, xiaotai_media_local_clip_t *c)
{
    (void)g;
    (void)c;
    assert(0);
    return XIAOTAI_MEDIA_INVALID;
}
xiaotai_media_status_t xiaotai_media_mix_start(uint64_t g, uint64_t t, uint32_t id, uint32_t gap)
{
    (void)g;
    (void)t;
    (void)id;
    (void)gap;
    assert(0);
    return XIAOTAI_MEDIA_INVALID;
}
xiaotai_media_status_t xiaotai_media_load_prompt(uint32_t id, const uint8_t *b, size_t n)
{
    (void)id;
    (void)b;
    (void)n;
    assert(0);
    return XIAOTAI_MEDIA_INVALID;
}
xiaotai_media_status_t xiaotai_media_playback_progress(uint64_t g, bool end, bool *d, uint64_t *n)
{
    (void)g;
    (void)end;
    (void)d;
    (void)n;
    assert(0);
    return XIAOTAI_MEDIA_INVALID;
}

int main(void)
{
    state.view.role = VIEW_STANDBY;
    state.fg_rtc_gen = 1000;
    g_live_variant.local_media_next = 1;
    g_live_variant.system_hooks.on_local_guide = retire_prompt;
    g_live_variant.system_hooks.ctx = &state;
    g_live_variant.media_ops.prompt_cancel = fence_prompt;
    speech_ready = true;
    state.registered = full = true;
    state.guide_request = 23;
    tick();
    CHECK_GUIDE(retirements == 1 && !queued && !current.id);
    /* Simulate another dispatch before a queued retirement can run. */
    full = false;
    tick();
    CHECK_GUIDE(fences == 2 && !state.guide_request && !queued && !current.id && ticks && !retry_fn);
    /* Neither an intervening external tick nor a successful first post
     * is required while the shared slot is busy. */
    full = true;
    fences = 0;
    state.guide_request = 23;
    tick();
    CHECK_GUIDE(retry_fn && !queued && !current.id && state.guide_request);
    xiaotai_timer_fn_t fire = retry_fn;
    retry_fn = NULL;
    fire(NULL);
    CHECK_GUIDE(retry_fn && !g_live_variant.local_tick_pending && !queued);
    full = false;
    fire = retry_fn;
    retry_fn = NULL;
    fire(NULL);
    CHECK_GUIDE(g_live_variant.local_tick_pending && !queued);
    tick();
    CHECK_GUIDE(!state.guide_request && !retry_fn && !queued && fences == 2);
    g_live_variant.media_ops.prompt_cancel = NULL;
    speech_ready = false;
    deny = true;
    tick();
    assert(!queued && !current.id);
    deny = false;
    tick();
    assert(queued && !active);
    complete();
    tick();
    assert(active && status.gen && status.gen < state.fg_rtc_gen);
    assert(mask == (XIAOTAI_RESOURCE_CAMERA | XIAOTAI_RESOURCE_AUDIO_IN));
    assert(live_watch_passive_mask_owner() == mask);
    xiaotai_lease_event_t stale = {.key = current, .change = XIAOTAI_LEASE_RETURN_REQUESTED};
    ++stale.key.generation;
    live_watch_lease_owner(&stale);
    tick();
    assert(!queued && active);
    live_lock_acquire();
    assert(live_watch_defer_locked(state.fg_rtc_gen, true));
    live_lock_release();
    refuse = true;
    tick();
    assert(!web && !queued && active && !returned);
    refuse = false;
    tick();
    assert(queued && !web && active);
    complete();
    assert(!web && !active && closed == 1 && !returned);
    tick();
    assert(web && returned == 1 && !queued);
    assert(!live_watch_passive_mask_owner());
    web = false;
    tick();
    assert(queued);
    cancel = true;
    assert(!live_watch_passive_mask_owner());
    live_watch_lease_owner(&(xiaotai_lease_event_t){.key = current, .change = XIAOTAI_LEASE_RETURN_REQUESTED});
    complete();
    deny = true;
    tick();
    assert(!hardware && closed == 1 && returned == 2);
    cancel = false;
    deny = false;
    fail = true;
    tick();
    complete();
    tick();
    assert(status.error && !hardware && !queued && closed == 2 && returned == 3);
    tick();
    assert(!queued);
    fail = false;
    now += 3000000;
    tick();
    complete();
    tick();
    assert(active && last < state.fg_rtc_gen);
    live_watch_reset_owner();
    assert(queued);
    complete();
    live_watch_quiesced();
    assert(!hardware && closed == 3);
#ifdef TEST_CALL_RING
    current = (xiaotai_lease_key_t){0}; /* Framework reset discarded its lease. */
    g_live_variant.media_ops.prompt_start = start_ring;
    g_live_variant.media_ops.prompt_cancel = stop_ring;
    snap.call.state = XIAOTAI_UI_CALL_RINGING;
    g_live_variant.account = ACCOUNT_REVOKED;
    live_ring_start_owner();
    assert(!prompt);
    g_live_variant.account = ACCOUNT_OPEN;
    snap.call.state = XIAOTAI_UI_CALL_IDLE;
    for (unsigned withdrawn = 0; withdrawn < 2; ++withdrawn) {
        tick();
        complete();
        tick();
        assert(active && current.id);
        const unsigned before = ticks;
        snap.call.state = XIAOTAI_UI_CALL_RINGING;
        web = true; /* Foreground activity prevents local reacquisition. */
        live_ring_start_owner();
        assert(ticks == before + 1 && !prompt);
        tick();
        assert(queued && active && !prompt);
        if (withdrawn) snap.call.state = XIAOTAI_UI_CALL_IDLE;
        complete();
        assert(!active && current.id && !prompt);
        tick();
        assert(!current.id && !queued && (withdrawn ? !prompt : !!prompt));
        live_ring_stop_owner();
        snap.call.state = XIAOTAI_UI_CALL_IDLE;
        web = false;
    }
#endif
    puts("sensor handoff passed");
    return 0;
}
#endif /* XIAOTAI_LIVE_LOCAL_UI */
