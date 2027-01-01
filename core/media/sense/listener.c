// SPDX-License-Identifier: MIT
/* A local consumer of the pipeline's existing microphone. Only the observer
 * task mutates the detector and sample buffers. The control task owns the
 * handles lent to its readers. The producer never waits for either task. */
#include "local.h"
#include "../stream/worker_status.h"
#include "../stream/observation.h"
#include "capture.h"
#include "wake.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai/task_scope.h"
#include <math.h>
#include <stdatomic.h>
#include <string.h>

#ifndef XT_SENSE_LISTENER_STACK_BYTES
#define XT_SENSE_LISTENER_STACK_BYTES (512u * 1024u)
#endif
_Static_assert(XT_SENSE_LISTENER_STACK_BYTES >= 8192u, "listener stack too small");

enum { FRAME_COUNT = 16 };
typedef xiaotai_media_local_clip_t Clip;
typedef xiaotai_media_local_status_t Status;
typedef xiaotai_media_local_options_t Options;
typedef struct {
    SensePcmFrame frame;
    uint64_t dropped;
} Observation;

static struct {
    uint64_t prepared;
    bool eligible, selected, running;
    Clip loans[REC_BUFFER_COUNT];
    int16_t *retired[REC_BUFFER_COUNT];
    Status view;
} owner;

static struct {
    xiaotai_task_scope_t *worker;
    xiaotai_signal_t ready, signal;
    xiaotai_queue_t snapshots;
    atomic_bool quit, fault, close_error;
    atomic_uint written, consumed;
    atomic_bool returned[REC_BUFFER_COUNT];
    Observation *frames;
    /* Single producer/single consumer. Each slot stays out of the producer's
     * free list after a take until the control owner releases its loan. */
    Clip clips[REC_BUFFER_COUNT];
    unsigned slot[REC_BUFFER_COUNT];
    atomic_uint put, got;
    Options options;
    Status current;
    uint64_t generation, next_ticket, next_sample, last_time, overflow;
    int init_error;
    RecCapture capture;
    xiaotai_media_wake_status_t wake;
} local;

static bool equal(const Clip *a, const Clip *b)
{
    return a->version == b->version && a->bytes == b->bytes &&
        a->generation == b->generation && a->ticket == b->ticket &&
        a->sequence == b->sequence && a->first_sample == b->first_sample &&
        a->pcm == b->pcm && a->samples == b->samples;
}

static void recycle(void)
{
    RecCapture *c = &local.capture;
    for (unsigned i = 0; i < REC_BUFFER_COUNT; i++)
        if (atomic_exchange(&local.returned[i], false))
            rec_capture_release(c, &c->buffers[i]);
}

static void collect(void)
{
    RecCapture *c = &local.capture;
    rec_capture_pump(c);
    for (unsigned n = 0; n < REC_BUFFER_COUNT; n++) {
        unsigned i = atomic_load(&local.put);
        if (i - atomic_load(&local.got) >= REC_BUFFER_COUNT) return;
        RecSegment *s = rec_capture_take(c);
        if (!s) return;
        if (local.next_ticket == UINT64_MAX) {
            atomic_store(&local.fault, true);
            return;
        }
        local.clips[i % REC_BUFFER_COUNT] = (Clip){
            .version = XIAOTAI_MEDIA_LOCAL_VERSION, .bytes = sizeof(Clip),
            .generation = local.generation, .ticket = ++local.next_ticket,
            .pcm = s->pcm, .samples = (uint32_t)s->samples,
            .first_sample = s->sample_start, .sequence = s->sequence
        };
        local.slot[i % REC_BUFFER_COUNT] = (unsigned)(s - c->buffers);
        atomic_store(&local.put, i + 1);
    }
}

static void consume(Observation *o)
{
    SensePcmFrame *f = &o->frame;
    RecCapture *c = &local.capture;
    Status *v = &local.current;
    if (f->sample_start != local.next_sample ||
        (local.next_sample && (f->monotonic_ns <= local.last_time ||
         f->monotonic_ns - local.last_time > UINT64_C(250000000)))) {
        v->gaps = rec_add(v->gaps, 1);
        rec_capture_gap(c, false);
        xt_wake_suspend();
    }
    local.next_sample = f->sample_start + f->sample_count;
    local.last_time = f->monotonic_ns;
    if (f->state != SENSE_LISTEN_READY) {
        rec_capture_gap(c, false);
        xt_wake_suspend();
        return;
    }
    v->samples = rec_add(v->samples, f->sample_count);
    if (local.options.flags & XIAOTAI_MEDIA_LOCAL_SCORES) {
        xt_wake_feed(f, &local.wake);
        if (local.wake.error) atomic_store(&local.fault, true);
        v->detections = local.wake.triggered;
        v->scores = local.wake.inferences;
        v->score_ppm = (uint32_t)(local.wake.score * 1000000.f + .5f);
    }
    if (local.options.flags & XIAOTAI_MEDIA_LOCAL_CLIPS) {
        if (f->aed_error) {
            rec_capture_gap(c, false);
            atomic_store(&local.fault, true);
            return;
        }
        double energy = 0;
        for (unsigned i = 0; i < f->sample_count; i++) energy += (double)f->pcm[i] * f->pcm[i];
        f->rms_dbfs = energy > 0 ? (float)(10 * log10(energy / (f->sample_count * 1073741824.0))) : -120.f;
        f->activity = (f->aed_event || f->aed_loud) ? SENSE_ACTIVITY_SOUND : SENSE_ACTIVITY_QUIET;
        rec_capture_feed(c, f);
        collect();
        v->recording = c->event_active;
        v->sequence = c->next_event;
        v->remaining_ms = !c->event_active && c->cooldown_until_ns > c->frame_ns ?
            (uint32_t)((c->cooldown_until_ns - c->frame_ns + 999999) / 1000000) : 0;
    }
    v->dropped_samples = rec_add(o->dropped, c->dropped_samples);
}

static void process(void *arg)
{
    (void)arg;
#ifdef XT_DEVICE_WAKE
    /* The shared scope starts at 15. Run all device inference, including
     * model setup, below capture (7), owner (5) and media control (4). */
    if (xiaotai_task_set_current_priority(3, NULL)) {
        local.init_error = -EIO;
        xiaotai_signal_give(&local.ready);
        return;
    }
#endif
    xt_wake_configure(local.options.threshold_ppm, &local.wake);
    local.init_error = local.wake.error;
    xiaotai_signal_give(&local.ready);
    while (!local.init_error && !atomic_load(&local.quit)) {
        (void)xiaotai_signal_take(&local.signal, 100);
        recycle();
        unsigned i = atomic_load(&local.consumed);
        while (i != atomic_load(&local.written) && !atomic_load(&local.quit)) {
            Observation *o = &local.frames[i % FRAME_COUNT];
            consume(o);
            rec_erase(o, sizeof(*o));
            atomic_store(&local.consumed, ++i);
            recycle();
            xiaotai_queue_overwrite(&local.snapshots, &local.current);
        }
    }
    /* Reap fences all reconfiguration. Never transfer a pending close to
     * a new analysis worker, including after setup failed. */
    for (unsigned delay = 10;;) {
        xt_wake_configure(0, &local.wake);
        if (!local.wake.error) break;
        atomic_store(&local.close_error, true);
        atomic_store(&local.fault, true);
        (void)xiaotai_signal_take(&local.signal, delay);
        if (delay < 160) delay *= 2;
    }
}

/* Mic producer is fenced by the stream before any stop/teardown. */
void xt_listener_observe(const xt_pcm_observation_t *o)
{
    if (!o || !o->pcm || !o->generation || o->generation != local.generation ||
        !o->sequence || o->sequence > UINT64_MAX / SENSE_PCM_SAMPLES ||
        o->pts_us > UINT64_MAX / 1000 || !owner.running || atomic_load(&local.fault)) return;
    unsigned i = atomic_load(&local.written);
    if (i - atomic_load(&local.consumed) >= FRAME_COUNT) {
        local.overflow = rec_add(local.overflow, SENSE_PCM_SAMPLES);
        return;
    }
    Observation *slot = &local.frames[i % FRAME_COUNT];
    slot->dropped = local.overflow;
    slot->frame = (SensePcmFrame){
        .capture_epoch = o->generation, .sample_count = SENSE_PCM_SAMPLES,
        .sample_start = (o->sequence - 1) * SENSE_PCM_SAMPLES, .monotonic_ns = o->pts_us * 1000,
        .aed_db = o->db, .aed_event = o->event, .aed_loud = o->loud, .aed_error = o->event_error,
        .state = o->playing ? SENSE_LISTEN_PLAYBACK : SENSE_LISTEN_READY
    };
    memcpy(slot->frame.pcm, o->pcm, sizeof(slot->frame.pcm));
    atomic_store(&local.written, i + 1);
    xiaotai_signal_give(&local.signal);
}

static bool valid(const Options *p)
{
    if (!p || p->version != XIAOTAI_MEDIA_LOCAL_VERSION || p->bytes != sizeof(*p) ||
        !p->flags || (p->flags & ~(XIAOTAI_MEDIA_LOCAL_CLIPS | XIAOTAI_MEDIA_LOCAL_SCORES))) return false;
    if (p->flags & XIAOTAI_MEDIA_LOCAL_CLIPS) {
        if (p->max_samples < XIAOTAI_MEDIA_CLIP_MIN_SAMPLES || p->max_samples > XIAOTAI_MEDIA_CLIP_MAX_SAMPLES ||
            p->holdoff_ms > XIAOTAI_MEDIA_HOLDOFF_MAX_MS) return false;
    } else if (p->max_samples || p->holdoff_ms) return false;
    return (p->flags & XIAOTAI_MEDIA_LOCAL_SCORES) ?
        p->threshold_ppm && p->threshold_ppm <= XIAOTAI_MEDIA_SCORE_MAX_PPM : !p->threshold_ppm;
}

static void free_frames(void)
{
    if (local.frames) {
        rec_erase(local.frames, FRAME_COUNT * sizeof(*local.frames));
        xiaotai_mem_free(local.frames);
        local.frames = NULL;
    }
}

/* Stop does not own a reader's samples. Detach just the lent buffers and
 * erase every other buffer, including PCM still queued for processing. */
static bool reap(uint32_t wait_ms)
{
    if (!local.worker) return true;
    if (xiaotai_scope_wait(&local.worker, wait_ms)) return false;
    xiaotai_signal_deinit(&local.ready);
    xiaotai_signal_deinit(&local.signal);
    xiaotai_queue_deinit(&local.snapshots);
    free_frames();
    for (unsigned i = 0; i < REC_BUFFER_COUNT; ++i)
        if (owner.loans[i].pcm) {
            owner.retired[i] = local.capture.buffers[i].pcm;
            local.capture.buffers[i].pcm = NULL;
        }
    rec_capture_destroy(&local.capture);
    local.generation = 0;
    return true;
}

void xt_local_prepare(uint64_t generation, const xiaotai_media_config_t *cfg)
{
    owner.prepared = generation;
    owner.eligible = cfg && cfg->capture && !cfg->transmit && !cfg->decode_audio &&
        !cfg->playback && !cfg->video && !cfg->down_video;
}
bool xt_local_enabled(uint64_t generation)
{
    return owner.selected && generation && generation == owner.prepared;
}
void xt_local_start(void)
{
    owner.eligible = false;
    owner.running = owner.selected;
}

xiaotai_media_status_t xt_sense_stop(uint32_t wait_ms)
{
    owner.eligible = owner.running = owner.selected = false;
    owner.prepared = 0;
    if (local.worker) {
        atomic_store(&local.quit, true);
        xiaotai_signal_give(&local.signal);
        bool done = reap(wait_ms);
        if (atomic_load(&local.close_error)) return XIAOTAI_MEDIA_IO;
        if (!done) return XIAOTAI_MEDIA_TIMEOUT;
    }
    return XIAOTAI_MEDIA_OK;
}

xiaotai_media_status_t xiaotai_media_enable_local(uint64_t g, const Options *options)
{
    if (!g || !valid(options)) return XIAOTAI_MEDIA_INVALID;
    if (g != owner.prepared || !owner.eligible || owner.selected) return XIAOTAI_MEDIA_STATE;
#ifdef XT_DEVICE_WAKE
    if (options->flags & XIAOTAI_MEDIA_LOCAL_CLIPS) return XIAOTAI_MEDIA_UNSUPPORTED;
#endif
    if (!reap(0)) return XIAOTAI_MEDIA_BUSY;
    for (unsigned i = 0; i < REC_BUFFER_COUNT; i++)
        if (owner.loans[i].pcm) return XIAOTAI_MEDIA_BUSY;
#if !defined(XT_WAKE_MODEL) && !defined(XT_WAKE_XIAOZHI)
    if (options->flags & XIAOTAI_MEDIA_LOCAL_SCORES) return XIAOTAI_MEDIA_UNSUPPORTED;
#endif
    local.options = *options;
    if ((options->flags & XIAOTAI_MEDIA_LOCAL_CLIPS) &&
        rec_capture_init(&local.capture, options->max_samples, options->holdoff_ms))
        return XIAOTAI_MEDIA_NO_MEMORY;
    local.frames = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, FRAME_COUNT, sizeof(*local.frames));
    if (!local.frames) goto capture;
    if (xiaotai_signal_init(&local.ready)) goto frames;
    if (xiaotai_signal_init(&local.signal)) goto ready;
    if (xiaotai_queue_init(&local.snapshots, 1, sizeof(Status), XIAOTAI_MEM_INTERNAL)) goto signal;
    local.generation = g;
    local.next_sample = local.last_time = local.next_ticket = local.overflow = 0;
    local.current = owner.view = (Status){
        .version = XIAOTAI_MEDIA_LOCAL_VERSION, .bytes = sizeof(Status),
        .generation = g, .flags = options->flags
    };
    atomic_store(&local.quit, false);
    atomic_store(&local.fault, false);
    atomic_store(&local.close_error, false);
    atomic_store(&local.put, 0);
    atomic_store(&local.got, 0);
    atomic_store(&local.consumed, 0);
    atomic_store(&local.written, 0);
    for (unsigned i = 0; i < REC_BUFFER_COUNT; i++) atomic_store(&local.returned[i], false);
    if (xiaotai_scope_start(&local.worker, &(const xiaotai_task_config_t){
        .name = "pcm_observer", .entry = process, .stack_bytes = XT_SENSE_LISTENER_STACK_BYTES,
#ifdef XT_DEVICE_WAKE
        .stack = xiaotai_mem_has_external() ? XIAOTAI_MEM_BULK : XIAOTAI_MEM_INTERNAL,
#else
        .stack = XIAOTAI_MEM_INTERNAL,
#endif
        .priority = 15, .core = XIAOTAI_CORE_ANY
    })) goto snapshots;
    bool ready_now = xiaotai_signal_take(&local.ready, 2000);
    if (!ready_now || local.init_error) {
        xiaotai_media_status_t status = ready_now ? worker_status(local.init_error) : XIAOTAI_MEDIA_IO;
        atomic_store(&local.quit, true);
        xiaotai_signal_give(&local.signal);
        (void)reap(100);
        return atomic_load(&local.close_error) ? XIAOTAI_MEDIA_IO : status;
    }
    owner.selected = true;
    return XIAOTAI_MEDIA_OK;

snapshots:
    local.generation = 0;
    xiaotai_queue_deinit(&local.snapshots);
signal:
    xiaotai_signal_deinit(&local.signal);
ready:
    xiaotai_signal_deinit(&local.ready);
frames:
    free_frames();
capture:
    rec_capture_destroy(&local.capture);
    return XIAOTAI_MEDIA_NO_MEMORY;
}

xiaotai_media_status_t xiaotai_media_get_local_status(uint64_t g, Status *out)
{
    if (!g || !out) return XIAOTAI_MEDIA_INVALID;
    if (!owner.running || owner.prepared != g) return XIAOTAI_MEDIA_STATE;
    if (atomic_load(&local.fault)) return XIAOTAI_MEDIA_IO;
    Status update;
    if (xiaotai_queue_receive(&local.snapshots, &update, 0)) owner.view = update;
    *out = owner.view;
    out->ready_clips = atomic_load(&local.put) - atomic_load(&local.got);
    return XIAOTAI_MEDIA_OK;
}

xiaotai_media_status_t xiaotai_media_take_local_clip(uint64_t g, Clip *out)
{
    if (!g || !out || !equal(out, &(Clip){0})) return XIAOTAI_MEDIA_INVALID;
    if (!owner.running || owner.prepared != g ||
        !(local.options.flags & XIAOTAI_MEDIA_LOCAL_CLIPS)) return XIAOTAI_MEDIA_STATE;
    if (atomic_load(&local.fault)) return XIAOTAI_MEDIA_IO;
    unsigned n = atomic_load(&local.got);
    if (n == atomic_load(&local.put)) return XIAOTAI_MEDIA_BUSY;
    Clip clip = local.clips[n % REC_BUFFER_COUNT];
    unsigned slot = local.slot[n % REC_BUFFER_COUNT];
    owner.loans[slot] = clip;
    atomic_store(&local.got, n + 1);
    *out = clip;
    return XIAOTAI_MEDIA_OK;
}

xiaotai_media_status_t xiaotai_media_return_local_clip(uint64_t g, Clip *clip)
{
    if (!g || !clip || !clip->pcm || !clip->generation || !clip->ticket || !clip->sequence ||
        !clip->samples || clip->samples > REC_CAP_MAX || clip->version != XIAOTAI_MEDIA_LOCAL_VERSION ||
        clip->bytes != sizeof(*clip)) return XIAOTAI_MEDIA_INVALID;
    if (g != clip->generation) return XIAOTAI_MEDIA_STATE;
    for (unsigned i = 0; i < REC_BUFFER_COUNT; ++i) {
        if (!equal(&owner.loans[i], clip)) continue;
        owner.loans[i] = (Clip){0};
        if (local.worker) {
            atomic_store(&local.returned[i], true);
            xiaotai_signal_give(&local.signal);
        } else {
            rec_erase(owner.retired[i], local.options.max_samples * sizeof(*clip->pcm));
            xiaotai_mem_free(owner.retired[i]);
            owner.retired[i] = NULL;
        }
        *clip = (Clip){0};
        return XIAOTAI_MEDIA_OK;
    }
    return XIAOTAI_MEDIA_STATE;
}
