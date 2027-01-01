// SPDX-License-Identifier: MIT
#include "../sense/local.h"
#include "../sense/wake.h"
#include "../stream/observation.h"
#include "xiaotai/port/os.h"
#include "xiaotai_mem_host.h"
#include "xz_wake_format.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

xiaotai_err_t __real_xiaotai_task_create(const xiaotai_task_config_t *, xiaotai_task_t *);
xiaotai_err_t __wrap_xiaotai_task_create(const xiaotai_task_config_t *cfg, xiaotai_task_t *task)
{
    if (!strcmp(cfg->name, "pcm_observer")) CHECK(cfg->stack_bytes == 512u * 1024u);
    return __real_xiaotai_task_create(cfg, task);
}

static int64_t now = 10000000;
static _Thread_local unsigned clock_reads;
static _Thread_local int64_t after_delta;

int64_t __wrap_xiaotai_time_us(void)
{
    return ++clock_reads == 2 ? now + after_delta : now;
}

static xiaotai_media_wake_status_t view;
static SensePcmFrame frame = {.sample_count = SENSE_PCM_SAMPLES, .state = SENSE_LISTEN_READY};

static void feed(unsigned n, int16_t sample)
{
    frame.pcm[0] = sample;
    while (n--) {
        frame.monotonic_ns = now * 1000;
        xt_wake_feed(&frame, &view);
        CHECK(!view.error);
        frame.sample_start += SENSE_PCM_SAMPLES;
        now += 20000;
    }
}

static void close_twice(void)
{
    for (int i = 0; i < 2; ++i) {
        xt_wake_configure(0, &view);
        CHECK(!view.error && !view.ready && !xiaotai_mem_host_outstanding());
    }
}

static void lifecycle(void)
{
    xt_wake_configure(850000, &view);
    CHECK(view.ready && !view.error && view.used && view.used < 32768);
    feed(1, 500);
    CHECK(!view.inferences);
    xt_wake_suspend();
    feed(1, 500);
    CHECK(!view.inferences);
    feed(1, 500);
    CHECK(view.inferences == 1 && view.warmed);
    frame.sample_start++;
    feed(1, 500);
    CHECK(view.gaps == 1 && !view.warmed);
    frame.sample_count--;
    feed(1, 500);
    frame.sample_count++;
    CHECK(view.gaps == 2 && view.inferences == 1);
    feed(2, 500);
    CHECK(view.warmed && view.inferences == 2);
    // Keep the next sample contiguous. A stale frame must be rejected
    // before inference, not by the second freshness check on completion.
    now += 400000;
    clock_reads = 0;
    xt_wake_feed(&frame, &view);
    CHECK(view.gaps == 3 && !view.warmed);
    CHECK(clock_reads == 1);
    feed(16, 0);
    CHECK(!view.triggered && !view.cooldown && view.warmed && view.score == 0.f);
    xt_wake_suspend();
    feed(16, 500);
    CHECK(view.triggered == 1 && view.cooldown && view.score >= view.threshold && view.score <= 1);
    uint64_t steps = view.inferences;
    xt_wake_suspend();
    feed(64, 500);
    CHECK(view.cooldown && view.triggered == 1 && view.inferences == steps);
    now += 5000000;
    feed(16, 500);
    CHECK(view.triggered == 2 && view.inferences > steps);
    xt_wake_configure(1000000, &view);
    feed(16, 500);
    CHECK(!view.triggered && view.inferences == 8 && view.score < 1);
    close_twice();
}

static void inference_clock(int64_t delta)
{
    xt_wake_configure(850000, &view);
    feed(3, 500);
    CHECK(view.warmed && view.inferences == 1 && !view.gaps);
    clock_reads = 0;
    after_delta = delta;
    feed(1, 500);
    after_delta = 0;
    CHECK(clock_reads == 2 && view.gaps == 1 && !view.warmed);
    CHECK(view.inferences == 1 && view.valid_samples == 3 * SENSE_PCM_SAMPLES);
    feed(2, 500);
    CHECK(view.warmed && view.inferences == 2 && view.gaps == 1);
    close_twice();
}

static void single(const void *model, size_t size, const char *word, unsigned ppm,
                   xiaotai_media_wake_status_t *status)
{
    xt_xiaozhi_configure(model, size, (xt_wake_words_t){&word, 1, NULL}, ppm, status);
}

static void product_words(void)
{
    const char *words[] = {"ni hao", "HH EY1"};
    xt_wake_words_t product = {words, 2, NULL};
    size_t size = xiaozhi_wake_model_size;
    xt_xiaozhi_configure(xiaozhi_wake_model, size, product, 850000, &view);
    CHECK(view.ready && !view.error);
    feed(16, 500);
    CHECK(view.triggered == 1 && view.score >= view.threshold);

    // Remove every Mandarin pulse before routing the first two to HH EY.
    _Alignas(16) unsigned char copy[16384];
    CHECK(size <= sizeof(copy) && size >= 448 * 25);
    memcpy(copy, xiaozhi_wake_model, size);
    unsigned char *head = copy + size - 448 * 25;
    memset(head, 0, 448 * 16);
    head[421 * 16] = head[418 * 16 + 1] = 64;
    xt_xiaozhi_configure(copy, size, product, 850000, &view);
    CHECK(view.ready && !view.error);
    feed(16, 500);
    CHECK(view.triggered == 1 && view.score >= view.threshold);

    product.override = "ni hao";
    xt_xiaozhi_configure(copy, size, product, 850000, &view);
    CHECK(view.ready && !view.error);
    feed(16, 500);
    CHECK(!view.triggered);
    product = (xt_wake_words_t){0};
    xt_xiaozhi_configure(xiaozhi_wake_model, size, product, 850000, &view);
    CHECK(!view.ready && view.error == -ENOTSUP && !xiaotai_mem_host_outstanding());
    product.override = "ni hao";
    xt_xiaozhi_configure(xiaozhi_wake_model, size, product, 850000, &view);
    CHECK(view.ready && !view.error);
    feed(16, 500);
    CHECK(view.triggered == 1);
    close_twice();

    // Isolate the second word in each order. Both peaks lie between the
    // two gates, so a saturated score cannot hide use of the first scale.
    const struct {
        const char *pair[2];
        unsigned first_token, second_token;
        unsigned char weight;
    } cases[] = {
        {{"ni hao", "HH EY1"}, 421, 418, 8},
        {{"HH EY1", "ni hao"}, 216, 115, 14},
    };
    const unsigned gates[] = {850000, 800000};
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        memset(head, 0, 448 * 16);
        head[cases[i].first_token * 16] = head[cases[i].second_token * 16 + 1] = cases[i].weight;
        for (size_t j = 0; j < sizeof(gates) / sizeof(*gates); ++j) {
            single(copy, size, cases[i].pair[1], gates[j], &view);
            CHECK(view.ready && !view.error);
            feed(16, 500);
            const xiaotai_media_wake_status_t alone = view;
            CHECK(alone.max_score > 0.80f && alone.max_score < 0.85f);
            CHECK(alone.triggered == (gates[j] == 800000));

            xt_wake_words_t pair = {cases[i].pair, 2, NULL};
            xt_xiaozhi_configure(copy, size, pair, gates[j], &view);
            CHECK(view.ready && !view.error);
            feed(16, 500);
            CHECK(view.triggered == alone.triggered);
            CHECK(view.max_score == alone.max_score);
        }
    }
    close_twice();

    product = (xt_wake_words_t){words, 2, NULL};
    xiaotai_mem_host_fail_nth(4);
    xt_xiaozhi_configure(copy, size, product, 850000, &view);
    CHECK(view.error == -ENOMEM && !view.ready && !xiaotai_mem_host_outstanding());
    const char *bad[] = {NULL, "ni hao", "ni;hao", "ni3 hao", "ni xyz"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        words[1] = bad[i];
        xt_xiaozhi_configure(copy, size, product, 850000, &view);
        CHECK(view.error == -EINVAL && !view.ready && !xiaotai_mem_host_outstanding());
    }
    const char *limit[] = {"ni hao", "ni tai", "ni xiao", "ni zhi", "ni an", "ni bei", "ni jing",
                           "ni men", "ni ren"};
    product = (xt_wake_words_t){limit, 8, NULL};
    xt_xiaozhi_configure(copy, size, product, 850000, &view);
    CHECK(view.ready && !view.error);
    product.count++;
    xt_xiaozhi_configure(copy, size, product, 850000, &view);
    CHECK(view.error == -EINVAL && !view.ready && !xiaotai_mem_host_outstanding());
}

static void configuration(void)
{
    xt_wake_configure(1000001, &view);
    CHECK(!view.ready && view.error == -EINVAL && !xiaotai_mem_host_outstanding());
    size_t size = xiaozhi_wake_model_size;
    _Alignas(16) unsigned char copy[16384];
    CHECK(size + 1 < sizeof(copy));
    memcpy(copy + 1, xiaozhi_wake_model, size);
    single(copy + 1, size, "ni hao", 850000, &view);
    CHECK(!view.ready && view.error == -EINVAL);
    for (unsigned i = 0; i < 9; ++i) {
        memcpy(copy, xiaozhi_wake_model, size);
        xz_wake_model_header_t h;
        memcpy(&h, copy, sizeof(h));
        size_t n = size;
        switch (i) {
        case 0: h.magic ^= 1; break;
        case 1: h.version++; break;
        case 2: n = sizeof(h) - 1; break;
        case 3: n--; break;
        case 4: n = h.total_size -= 16; break; // passes header, fails last layer
        case 5: h.vocab_size = 112; break;
        case 6: h.frame_ms = 20; break;
        case 7: h.ch = 17; break;
        case 8: h.flags |= XZ_WAKE_FLAG_CUSTOM_HEAD; break;
        }
        memcpy(copy, &h, sizeof(h));
        single(copy, n, "ni hao", 850000, &view);
        CHECK(!view.ready && view.error && !xiaotai_mem_host_outstanding());
    }
    const char *bad[] = {NULL, "", "   ", "ni", "hello ??", "ni xyz", "你好", "ni3 hao", "NI HAO",
                         "ni;hao", "ni\thao", "ni HH", "HH EY3", "HH E1Y", "ni  hao",
                         "zhuang zhuang zhuang zhuang zhuang zhuang zhuang zhuang zhuang zhuang",
                         "ni ni ni ni ni ni ni ni ni ni ni ni ni ni ni ni ni"};
    for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        single(xiaozhi_wake_model, size, bad[i], 850000, &view);
        CHECK(!view.ready && view.error == -EINVAL);
    }
    single(xiaozhi_wake_model, size, "ni hao", 850000, &view);
    CHECK(view.ready && !view.error);
    feed(16, 500);
    CHECK(view.triggered == 1 && view.inferences < 7);
    single(xiaozhi_wake_model, size, "HH EY1", 850000, &view);
    feed(16, 500);
    CHECK(!view.triggered);
    // Route the first two pulses to the English head instead. The final
    // layer has 16 weights, one bias, one multiplier and one shift per row.
    memcpy(copy, xiaozhi_wake_model, size);
    CHECK(size >= 448 * 25);
    unsigned char *head = copy + size - 448 * 25;
    head[421 * 16] = head[418 * 16 + 1] = 64; // HH EY
    single(copy, size, "HH EY1", 850000, &view);
    CHECK(view.ready && !view.error);
    feed(16, 500);
    CHECK(view.triggered == 1);
    close_twice();
    for (unsigned i = 1; i <= 3; ++i) {
        xiaotai_mem_host_fail_nth(i);
        xt_wake_configure(850000, &view);
        CHECK(!view.ready && view.error == -ENOMEM && !xiaotai_mem_host_fail_pending());
        close_twice();
    }
}

static void scores(void)
{
    xiaotai_media_local_options_t options = {
        .version = XIAOTAI_MEDIA_LOCAL_VERSION, .bytes = sizeof(options),
        .flags = XIAOTAI_MEDIA_LOCAL_SCORES, .threshold_ppm = 850000
    };
    xt_local_prepare(1, &(xiaotai_media_config_t){.capture = true});
    CHECK(xiaotai_media_enable_local(1, &options) == XIAOTAI_MEDIA_OK);
    xt_local_start();
    int16_t pcm[SENSE_PCM_SAMPLES] = {500};
    xiaotai_media_local_status_t status = {0};
    for (unsigned i = 1; i <= 16; ++i) {
        xt_listener_observe(&(xt_pcm_observation_t){
            .generation = 1, .sequence = i, .pts_us = now + i, .pcm = pcm
        });
        for (unsigned retry = 0; retry < 1000; ++retry) {
            CHECK(xiaotai_media_get_local_status(1, &status) == XIAOTAI_MEDIA_OK);
            if (status.samples == i * SENSE_PCM_SAMPLES) break;
            xiaotai_delay_ms(1);
        }
        CHECK(status.samples == i * SENSE_PCM_SAMPLES);
    }
    CHECK(status.scores >= 7 && status.detections == 1);
    CHECK(status.score_ppm >= options.threshold_ppm && status.score_ppm <= 1000000);
    CHECK(!xt_sense_stop(2000) && !xt_sense_stop(0));
    CHECK(!xiaotai_mem_host_outstanding());
}

int main(void)
{
    scores();
    lifecycle();
    inference_clock(300001);
    inference_clock(-1);
    configuration();
    product_words();
    return 0;
}
