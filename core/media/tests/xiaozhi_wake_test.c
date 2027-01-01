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

static void configuration(void)
{
    xt_wake_configure(1000001, &view);
    CHECK(!view.ready && view.error == -EINVAL && !xiaotai_mem_host_outstanding());
    size_t size = xiaozhi_wake_model_size;
    _Alignas(16) unsigned char copy[16384];
    CHECK(size + 1 < sizeof(copy));
    memcpy(copy + 1, xiaozhi_wake_model, size);
    xt_xiaozhi_configure(copy + 1, size, "ni hao", 850000, &view);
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
        xt_xiaozhi_configure(copy, n, "ni hao", 850000, &view);
        CHECK(!view.ready && view.error && !xiaotai_mem_host_outstanding());
    }
    const char *bad[] = {NULL, "", "   ", "ni", "hello ??", "ni xyz", "你好",
                         "ni ni ni ni ni ni ni ni ni ni ni ni ni ni ni ni ni"};
    for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        xt_xiaozhi_configure(xiaozhi_wake_model, size, bad[i], 850000, &view);
        CHECK(!view.ready && view.error == -EINVAL);
    }
    xt_xiaozhi_configure(xiaozhi_wake_model, size, "ni hao", 850000, &view);
    CHECK(view.ready && !view.error);
    feed(16, 500);
    CHECK(view.triggered == 1 && view.inferences < 7);
    xt_xiaozhi_configure(xiaozhi_wake_model, size, "HH EY1", 850000, &view);
    feed(16, 500);
    CHECK(!view.triggered);
    // Route the first two pulses to the English head instead. The final
    // layer has 16 weights, one bias, one multiplier and one shift per row.
    memcpy(copy, xiaozhi_wake_model, size);
    CHECK(size >= 448 * 25);
    unsigned char *head = copy + size - 448 * 25;
    head[421 * 16] = head[418 * 16 + 1] = 64; // HH EY
    xt_xiaozhi_configure(copy, size, "HH EY1", 850000, &view);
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
    return 0;
}
