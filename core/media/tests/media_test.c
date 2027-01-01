// SPDX-License-Identifier: MIT
/* core/media: A-law against the standard's values, the 2:1 converters, and
 * the bridge end to end (16 kHz tone -> PCMA 8 kHz -> 16 kHz) with its frame
 * counts, refusals and idempotent open/close. No libm: tones come from the
 * two-term recurrence with a fixed cosine. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xiaotai/media.h"
#include "xiaotai/media_control.h"
#include "xiaotai/mjpeg.h"

#define CHECK(condition)                                                                  \
    do {                                                                                  \
        if (!(condition)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
            exit(1);                                                                      \
        }                                                                                 \
    } while (0)

#define FRAMES 50U
#define TOTAL (FRAMES * XIAOTAI_MEDIA_BOARD_FRAME)

/* cos(2 pi f / 16000) for the tones used. */
#define COS_500HZ 0.98078528040323043
#define COS_6000HZ (-0.70710678118654746)

static void tone(int16_t *out, size_t n, double amplitude, double cosine, double sine_step)
{
    /* x[n] = 2 c x[n-1] - x[n-2], x[0] = 0, x[1] = A sin(w). */
    double a = 0.0, b = amplitude * sine_step;
    for (size_t i = 0; i < n; ++i) {
        out[i] = (int16_t)(a >= 0 ? a + 0.5 : a - 0.5);
        const double next = 2.0 * cosine * b - a;
        a = b;
        b = next;
    }
}

static void alaw(void)
{
    CHECK(xiaotai_media_alaw_encode_sample(0) == 0xD5 && xiaotai_media_alaw_encode_sample(-1) == 0x55);
    CHECK(xiaotai_media_alaw_decode_sample(0xD5) == 8 && xiaotai_media_alaw_decode_sample(0x55) == -8);
    CHECK(xiaotai_media_alaw_encode_sample(32767) == 0xAA && xiaotai_media_alaw_encode_sample(-32768) == 0x2A);
    CHECK(xiaotai_media_alaw_decode_sample(0xAA) == 32256 && xiaotai_media_alaw_decode_sample(0x2A) == -32256);
    for (unsigned code = 0; code < 256; ++code)
        CHECK(xiaotai_media_alaw_encode_sample(xiaotai_media_alaw_decode_sample((uint8_t)code)) == code);
    int worst_small = 0, worst = 0;
    for (int32_t x = INT16_MIN; x <= INT16_MAX; ++x) {
        const int err = abs(x - xiaotai_media_alaw_decode_sample(xiaotai_media_alaw_encode_sample((int16_t)x)));
        if (abs(x) < 512 && err > worst_small) worst_small = err;
        if (err > worst) worst = err;
    }
    CHECK(worst_small <= 8 && worst <= 1024); /* half an interval: 8 at the bottom, 1024 at the top */
}

static void converters(void)
{
    int16_t in[64], out[64];
    for (size_t i = 0; i < 64; ++i) in[i] = 1000;
    xiaotai_media_down2_t down;
    xiaotai_media_down2_reset(&down);
    CHECK(xiaotai_media_down2_process(&down, in, 64, out, 32) == 32);
    for (size_t i = 0; i < 32; ++i) CHECK(abs(out[i] - 1000) <= 2);
    CHECK(xiaotai_media_down2_process(&down, in, 63, out, 32) == 0); /* odd count */
    xiaotai_media_up2_t up = {0};
    CHECK(xiaotai_media_up2_process(&up, in, 16, out, 64) == 0); /* not reset */
    xiaotai_media_up2_reset(&up, 1000);
    CHECK(xiaotai_media_up2_process(&up, in, 32, out, 64) == 64);
    for (size_t i = 0; i < 64; ++i) CHECK(abs(out[i] - 1000) <= 2);
}

static int16_t s_in[TOTAL], s_out[TOTAL];

/* Runs the tone through the bridge frame by frame; returns the frames out. */
static unsigned run(xiaotai_media_bridge_t *b, const int16_t *in, int16_t *out)
{
    unsigned frames = 0;
    for (size_t f = 0; f < FRAMES; ++f) {
        uint8_t pcma[XIAOTAI_MEDIA_NET_FRAME];
        size_t size = 0, samples = 0;
        CHECK(xiaotai_media_bridge_uplink(b, in + f * XIAOTAI_MEDIA_BOARD_FRAME, XIAOTAI_MEDIA_BOARD_FRAME, pcma,
                                          sizeof pcma, &size) == XIAOTAI_OK);
        CHECK(size == XIAOTAI_MEDIA_NET_FRAME);
        CHECK(xiaotai_media_bridge_downlink(b, pcma, size, out + f * XIAOTAI_MEDIA_BOARD_FRAME,
                                            XIAOTAI_MEDIA_BOARD_FRAME, &samples) == XIAOTAI_OK);
        CHECK(samples == XIAOTAI_MEDIA_BOARD_FRAME);
        ++frames;
    }
    return frames;
}

static double energy(const int16_t *x, size_t from, size_t n)
{
    double e = 0;
    for (size_t i = from; i < from + n; ++i) e += (double)x[i] * x[i];
    return e;
}

/* Signal-to-error ratio of out against in delayed by the best lag. */
static double best_snr(unsigned *lag_out)
{
    const size_t from = 4U * XIAOTAI_MEDIA_BOARD_FRAME, n = TOTAL - from - 128U;
    double best = 0;
    for (unsigned lag = 0; lag < 128; ++lag) {
        double err = 0;
        for (size_t i = from; i < from + n; ++i) {
            const double d = (double)s_out[i] - s_in[i - lag];
            err += d * d;
        }
        const double snr = energy(s_in, from, n) / (err > 1 ? err : 1);
        if (snr > best) {
            best = snr;
            *lag_out = lag;
        }
    }
    return best;
}

static void bridge(void)
{
    xiaotai_media_bridge_t b;
    xiaotai_media_bridge_init(&b);
    uint8_t pcma[XIAOTAI_MEDIA_NET_FRAME_MAX];
    int16_t pcm[2U * XIAOTAI_MEDIA_NET_FRAME_MAX];
    size_t size, samples;

    /* Closed: refused and counted. */
    CHECK(xiaotai_media_bridge_uplink(&b, pcm, XIAOTAI_MEDIA_BOARD_FRAME, pcma, sizeof pcma, &size) ==
          XIAOTAI_ERR_INVALID_STATE);
    CHECK(xiaotai_media_bridge_downlink(&b, pcma, 160, pcm, sizeof pcm / 2, &samples) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(!xiaotai_media_bridge_close(&b) && b.stats.refused == 2);

    /* 500 Hz at -12 dBFS through the whole chain. */
    CHECK(xiaotai_media_bridge_open(&b) == XIAOTAI_OK && xiaotai_media_bridge_is_open(&b));
    CHECK(xiaotai_media_bridge_open(&b) == XIAOTAI_ERR_INVALID_STATE);
    tone(s_in, TOTAL, 8000.0, COS_500HZ, 0.19509032201612825);
    CHECK(run(&b, s_in, s_out) == FRAMES);
    unsigned lag = 0;
    const double snr = best_snr(&lag);
    const double ratio = energy(s_out, 1000, TOTAL - 2000) / energy(s_in, 1000, TOTAL - 2000);
    printf("core_media: 500 Hz through PCMA 8 kHz: SNR %.1f (x), lag %u samples, energy ratio %.3f\n", snr, lag,
           ratio);
    CHECK(snr > 316.0); /* > 25 dB */
    CHECK(ratio > 0.9 && ratio < 1.1);
    CHECK(b.stats.frames_up == FRAMES && b.stats.frames_down == FRAMES && b.stats.refused == 2);

    /* Wrong lengths: refused, state untouched. */
    CHECK(xiaotai_media_bridge_uplink(&b, pcm, 160, pcma, sizeof pcma, &size) == XIAOTAI_ERR_INVALID_SIZE);
    CHECK(xiaotai_media_bridge_downlink(&b, pcma, 0, pcm, sizeof pcm / 2, &samples) == XIAOTAI_ERR_INVALID_SIZE);
    CHECK(xiaotai_media_bridge_downlink(&b, pcma, XIAOTAI_MEDIA_NET_FRAME_MAX + 1, pcm, sizeof pcm / 2,
                                        &samples) == XIAOTAI_ERR_INVALID_SIZE);
    CHECK(xiaotai_media_bridge_downlink(&b, pcma, 160, pcm, 100, &samples) == XIAOTAI_ERR_INVALID_SIZE);
    CHECK(b.stats.refused == 6 && b.stats.frames_up == FRAMES);
    /* A 40 ms network frame gives 640 board samples. */
    memset(pcma, 0xD5, sizeof pcma);
    CHECK(xiaotai_media_bridge_downlink(&b, pcma, XIAOTAI_MEDIA_NET_FRAME_MAX, pcm, sizeof pcm / 2, &samples) ==
              XIAOTAI_OK &&
          samples == 2U * XIAOTAI_MEDIA_NET_FRAME_MAX);

    /* Idempotent close, then a new stream starts clean. */
    CHECK(xiaotai_media_bridge_close(&b) && !xiaotai_media_bridge_close(&b));
    CHECK(b.stats.opens == 1 && b.stats.closes == 1);
    CHECK(xiaotai_media_bridge_open(&b) == XIAOTAI_OK);

    /* 6 kHz is above the network's band: the uplink filter removes it. */
    tone(s_in, TOTAL, 8000.0, COS_6000HZ, 0.70710678118654757);
    CHECK(run(&b, s_in, s_out) == FRAMES);
    const double stop = energy(s_out, 1000, TOTAL - 2000) / energy(s_in, 1000, TOTAL - 2000);
    printf("core_media: 6 kHz energy after the bridge %.4f of the input\n", stop);
    CHECK(stop < 0.01);
    CHECK(xiaotai_media_bridge_close(&b) && b.stats.closes == 2 && b.stats.frames_up == 2U * FRAMES);
}

/* MJPEG frames: a whole JPEG passes; empty, cut or run-together ones do not. */
static void mjpeg(void)
{
    static const uint8_t jpeg[] = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 'J', 'F', 'I', 'F', 0x00, 0xFF, 0xD9};
    CHECK(xiaotai_mjpeg_check(jpeg, sizeof jpeg) == XIAOTAI_MJPEG_OK);
    static const uint8_t smallest[] = {0xFF, 0xD8, 0xFF, 0xD9};
    CHECK(xiaotai_mjpeg_check(smallest, sizeof smallest) == XIAOTAI_MJPEG_OK);
    CHECK(xiaotai_mjpeg_check(NULL, 8) == XIAOTAI_MJPEG_EMPTY);
    CHECK(xiaotai_mjpeg_check(jpeg, 0) == XIAOTAI_MJPEG_EMPTY);
    CHECK(xiaotai_mjpeg_check(jpeg, 3) == XIAOTAI_MJPEG_EMPTY);
    CHECK(xiaotai_mjpeg_check(jpeg + 2, sizeof jpeg - 2) == XIAOTAI_MJPEG_NO_SOI);  /* cut at the front */
    CHECK(xiaotai_mjpeg_check(jpeg, sizeof jpeg - 2) == XIAOTAI_MJPEG_NO_EOI);      /* cut at the end */
    static const uint8_t h264[] = {0, 0, 0, 1, 0x67, 0x42, 0xFF, 0xD9};
    CHECK(xiaotai_mjpeg_check(h264, sizeof h264) == XIAOTAI_MJPEG_NO_SOI);          /* another codec */
    static const uint8_t trailing[] = {0xFF, 0xD8, 0xFF, 0xD9, 0x00};
    CHECK(xiaotai_mjpeg_check(trailing, sizeof trailing) == XIAOTAI_MJPEG_NO_EOI);  /* run into the next */
    CHECK(!strcmp(xiaotai_mjpeg_fault_name(XIAOTAI_MJPEG_NO_SOI), "no SOI"));
    CHECK(!strcmp(xiaotai_mjpeg_fault_name((xiaotai_mjpeg_fault_t)9), "?"));
}

int main(void)
{
    const unsigned invalid_modes[] = {4U, 255U, (unsigned)-1};
    for (size_t i = 0; i < sizeof(invalid_modes) / sizeof(invalid_modes[0]); ++i) {
        CHECK(xiaotai_video_duplex_bit(invalid_modes[i], XIAOTAI_VIDEO_H265) == 0);
        CHECK(xiaotai_video_duplex_bit(XIAOTAI_VIDEO_H265, invalid_modes[i]) == 0);
    }
    alaw();
    converters();
    bridge();
    mjpeg();
    printf("core_media: all checks passed\n");
    return 0;
}
