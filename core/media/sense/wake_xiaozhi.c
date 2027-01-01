// SPDX-License-Identifier: MIT
#include "wake.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xz_wake.h"
#include <errno.h>
#include <math.h>

_Static_assert(REC_RATE == XZ_WAKE_FBANK_SAMPLE_RATE, "expected mono 16 kHz");
_Static_assert(SENSE_PCM_SAMPLES == 2 * XZ_WAKE_FBANK_FRAME_SHIFT, "expected 20 ms PCM");

static struct {
    xz_wake_t engine;
    void *arena;
    size_t bytes;
    uint64_t expected, until;
    float scale;
} wake;

static void *allocate(size_t size, void *context)
{
    (void)context;
    return xiaotai_mem_alloc(XIAOTAI_MEM_BULK, size);
}

static void release(void *buffer, void *context)
{
    (void)context;
    xiaotai_mem_free(buffer);
}

static void close_model(void)
{
    if (wake.arena) {
        xz_wake_deinit(&wake.engine);
        rec_erase(wake.arena, wake.bytes);
        xiaotai_mem_free(wake.arena);
    }
    rec_erase(&wake, sizeof(wake));
}

void xt_wake_suspend(void)
{
    if (!wake.arena) return;
    xz_wake_reset(&wake.engine);
    wake.expected = 0;  // Preserve the monotonic cooldown across pauses.
}

static int open_model(const void *model, size_t size, const char *phrase, unsigned ppm)
{
    if (!model || ((uintptr_t)model & 15u) || size < sizeof(xz_wake_model_header_t) ||
        !phrase || ppm > 1000000) return -EINVAL;
    const xz_wake_model_header_t *h = model;
    // The build verifies the pinned bytes. Reject incompatible v1 layouts
    // before the engine maps tensors or we allocate the streaming arena.
    if (h->total_size != size || h->frame_ms != 40 || h->vocab_size != 448 ||
        (h->flags & XZ_WAKE_FLAG_CUSTOM_HEAD)) return -EINVAL;
    wake.bytes = xz_wake_net_required_arena(model, size);
    if (!wake.bytes || wake.bytes > size) return -EINVAL;

    uint16_t tokens[XZ_WAKE_MAX_KW_TOKENS];
    int count = xz_wake_parse_pronunciation(phrase, tokens, XZ_WAKE_MAX_KW_TOKENS);
    if (count < 2) return -EINVAL;
    wake.arena = xiaotai_mem_aligned(XIAOTAI_MEM_BULK, 16, wake.bytes);
    if (!wake.arena) return -ENOMEM;
    if (xz_wake_init(&wake.engine, model, size, wake.arena, wake.bytes, NULL)) return -EINVAL;
    xz_wake_set_allocator(&wake.engine, allocate, release, NULL);

    // Map the recommended log score to the existing middle sensitivity
    // (850000 ppm) and a perfect match to 1. Apply the inverse to the gate.
    float recommended = xz_wake_recommend_threshold(tokens, count, h->ch < 96);
    wake.scale = -0.15f / recommended;
    float gate = ((float)ppm / 1000000.f - 1.f) / wake.scale;
    if (xz_wake_add_keyword_u16(&wake.engine, 1, NULL, tokens, count, NULL, NULL, 0, gate) < 0)
        return -ENOMEM;
    return 0;
}

void xt_xiaozhi_configure(const void *model, size_t size, const char *phrase,
                          unsigned ppm, xiaotai_media_wake_status_t *v)
{
    close_model();
    *v = (xiaotai_media_wake_status_t){.threshold_ppm = ppm};
    if (!ppm) return;
    v->error = open_model(model, size, phrase, ppm);
    if (v->error) {
        close_model();
        return;
    }
    v->threshold = (float)ppm / 1000000.f;
    v->used = v->capacity = wake.bytes;
    v->ready = true;
}

static bool fresh(uint64_t now, uint64_t stamp)
{
    return stamp <= now ? now - stamp <= 300000 : stamp - now <= 50000;
}

static void gap(xiaotai_media_wake_status_t *v)
{
    xt_wake_suspend();
    v->warmed = false;
    v->gaps = rec_add(v->gaps, 1);
}

void xt_wake_feed(const SensePcmFrame *frame, xiaotai_media_wake_status_t *v)
{
    if (!wake.arena || v->error || !v->threshold_ppm) return;
    uint64_t now = (uint64_t)xiaotai_time_us(), stamp = frame->monotonic_ns / 1000;
    v->cooldown = now < wake.until;
    if (v->cooldown) return;
    if (frame->sample_count != SENSE_PCM_SAMPLES || !fresh(now, stamp) ||
        (wake.expected && frame->sample_start != wake.expected)) {
        gap(v);
        return;
    }
    xz_wake_result_t result;
    int hit = xz_wake_feed(&wake.engine, frame->pcm, frame->sample_count, &result);
    uint64_t after = (uint64_t)xiaotai_time_us();
    if (hit < 0 || !isfinite(wake.engine.decoder.last_best_score)) {
        v->error = -EIO;
        return;
    }
    if (after < now || !fresh(after, stamp)) {
        gap(v);
        return;
    }
    wake.expected = frame->sample_start + frame->sample_count;
    v->valid_samples = rec_add(v->valid_samples, frame->sample_count);
    v->total_us = rec_add(v->total_us, after - now);
    if (v->max_us < after - now) v->max_us = after - now;
    if (!result.steps_run) return;
    v->inferences = rec_add(v->inferences, result.steps_run);
    v->warmed = true;
    float score = 1.f + wake.engine.decoder.last_best_score * wake.scale;
    v->score = result.suppressed_quiet ? 0.f : fminf(1.f, fmaxf(0.f, score));
    if (v->max_score < v->score) v->max_score = v->score;
    if (hit) {
        v->triggered = rec_add(v->triggered, 1);
        v->cooldown = true;
        v->warmed = false;
        wake.until = rec_add(after, 5000000);
        xt_wake_suspend();
    }
}
