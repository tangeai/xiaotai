// SPDX-License-Identifier: MIT
#include "wake.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xz_wake.h"
#include <errno.h>
#include <math.h>
#include <string.h>

// Keep in sync with tools/firmware/wake_words.py.
enum { MAX_WORDS = 8, MAX_CHARS = 63 };
_Static_assert(XZ_WAKE_MAX_KW_TOKENS == 16, "unexpected token limit");

_Static_assert(REC_RATE == XZ_WAKE_FBANK_SAMPLE_RATE, "expected mono 16 kHz");
_Static_assert(SENSE_PCM_SAMPLES == 2 * XZ_WAKE_FBANK_FRAME_SHIFT, "expected 20 ms PCM");

static struct {
    xz_wake_t *engine;
    size_t bytes;
    uint64_t expected, until;
    float scale[MAX_WORDS];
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
    if (wake.engine) {
        xz_wake_deinit(wake.engine);
        rec_erase(wake.engine, sizeof(xz_wake_t) + wake.bytes);
        xiaotai_mem_free(wake.engine);
    }
    rec_erase(&wake, sizeof(wake));
}

void xt_wake_suspend(void)
{
    if (!wake.engine) return;
    xz_wake_reset(wake.engine);
    wake.expected = 0;  // Preserve the monotonic cooldown across pauses.
}

// The upstream parser also accepts punctuation, tone numbers and case
// fallback. Only accept the canonical spelling emitted by the product tools.
static int parse_word(const char *word, uint16_t *tokens)
{
    if (!word || !*word) return -EINVAL;
    bool english = *word >= 'A' && *word <= 'Z';
    for (size_t i = 0; word[i]; ++i) {
        if (i >= MAX_CHARS) return -EINVAL;
        char c = word[i];
        if (c == ' ' && i && word[i - 1] != ' ' && word[i + 1]) continue;
        if (english) {
            if (c >= 'A' && c <= 'Z') continue;
            if (c >= '0' && c <= '2' && i && word[i - 1] != ' ' &&
                (!word[i + 1] || word[i + 1] == ' ')) continue;
        } else if (c >= 'a' && c <= 'z') continue;
        return -EINVAL;
    }
    int count = xz_wake_parse_pronunciation(word, tokens, XZ_WAKE_MAX_KW_TOKENS);
    if (count < 2) return -EINVAL;
    for (int i = 0; i < count; ++i) {
        if ((tokens[i] >= XZ_WAKE_UNI448_EN_START) != english) return -EINVAL;
    }
    return count;
}

static int register_words(xt_wake_words_t words, unsigned ppm, bool compact)
{
    uint16_t tokens[MAX_WORDS][XZ_WAKE_MAX_KW_TOKENS];
    int lengths[MAX_WORDS];
    for (size_t i = 0; i < words.count; ++i) {
        int count = parse_word(words.words[i], tokens[i]);
        if (count < 0) return count;
        lengths[i] = count;
        for (size_t j = 0; j < i; ++j) {
            if (lengths[j] == count && !memcmp(tokens[j], tokens[i], count * sizeof(uint16_t)))
                return -EINVAL;
        }
        // Map each recommended log score to 850000 ppm and a perfect match to 1.
        float recommended = xz_wake_recommend_threshold(tokens[i], count, compact);
        wake.scale[i] = -0.15f / recommended;
        float gate = ((float)ppm / 1000000.f - 1.f) / wake.scale[i];
        if (xz_wake_add_keyword_u16(wake.engine, (int)i + 1, NULL, tokens[i], count,
                                    NULL, NULL, 0, gate) < 0) return -ENOMEM;
    }
    return 0;
}

static int open_model(const void *model, size_t size, xt_wake_words_t words, unsigned ppm)
{
    if (!model || ((uintptr_t)model & 15u) || size < sizeof(xz_wake_model_header_t) ||
        ppm > 1000000) return -EINVAL;
    if (words.override) {
        words.words = &words.override;
        words.count = 1;
    }
    if (!words.count) return -ENOTSUP;
    if (!words.words || words.count > MAX_WORDS) return -EINVAL;
    const xz_wake_model_header_t *h = model;
    // The build verifies the pinned bytes. Reject incompatible v1 layouts
    // before the engine maps tensors or we allocate the streaming arena.
    if (h->total_size != size || h->frame_ms != 40 || h->vocab_size != 448 ||
        (h->flags & XZ_WAKE_FLAG_CUSTOM_HEAD)) return -EINVAL;
    wake.bytes = xz_wake_net_required_arena(model, size);
    if (!wake.bytes || wake.bytes > size) return -EINVAL;

    // Keep the filterbank, decoder and network together in bulk memory.
    // The model remains borrowed. Only this aligned working set is writable.
    _Static_assert(sizeof(xz_wake_t) % 16 == 0, "unaligned network arena");
    if (wake.bytes > SIZE_MAX - sizeof(xz_wake_t)) return -EINVAL;
    wake.engine = xiaotai_mem_aligned(XIAOTAI_MEM_BULK, 16, sizeof(xz_wake_t) + wake.bytes);
    if (!wake.engine) return -ENOMEM;
    if (xz_wake_init(wake.engine, model, size, wake.engine + 1, wake.bytes, NULL)) return -EINVAL;
    xz_wake_set_allocator(wake.engine, allocate, release, NULL);

    return register_words(words, ppm, h->ch < 96);
}

void xt_xiaozhi_configure(const void *model, size_t size, xt_wake_words_t words,
                          unsigned ppm, xiaotai_media_wake_status_t *v)
{
    close_model();
    *v = (xiaotai_media_wake_status_t){.threshold_ppm = ppm};
    if (!ppm) return;
    v->error = open_model(model, size, words, ppm);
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
    if (!wake.engine || v->error || !v->threshold_ppm) return;
    uint64_t now = (uint64_t)xiaotai_time_us(), stamp = frame->monotonic_ns / 1000;
    v->cooldown = now < wake.until;
    if (v->cooldown) return;
    if (frame->sample_count != SENSE_PCM_SAMPLES || !fresh(now, stamp) ||
        (wake.expected && frame->sample_start != wake.expected)) {
        gap(v);
        return;
    }
    xz_wake_result_t result;
    int hit = xz_wake_feed(wake.engine, frame->pcm, frame->sample_count, &result);
    uint64_t after = (uint64_t)xiaotai_time_us();
    if (hit < 0 || !isfinite(wake.engine->decoder.last_best_score)) {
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
    int id = wake.engine->decoder.last_best_id;
    float score = id > 0 && id <= MAX_WORDS ?
        1.f + wake.engine->decoder.last_best_score * wake.scale[id - 1] : 0.f;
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
