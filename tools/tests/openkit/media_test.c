// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "dev_playout.h"
#include "g711_codec.h"
#include "mjpeg.h"

static void alaw(void)
{
    /* Signed PCM, including the two asymmetric endpoints. */
    assert(demo_g711_alaw_encode_sample(0) == 0xd5);
    assert(demo_g711_alaw_encode_sample(-1) == 0x55);
    assert(demo_g711_alaw_encode_sample(INT16_MIN) == 0x2a);
    assert(demo_g711_alaw_encode_sample(INT16_MAX) == 0xaa);
    assert(demo_g711_alaw_decode_sample(0xd5) == 8);
    assert(demo_g711_alaw_decode_sample(0x55) == -8);
    int last = INT16_MIN;
    for (int x = INT16_MIN; x <= INT16_MAX; ++x) {
        int y = demo_g711_alaw_decode_sample(demo_g711_alaw_encode_sample((int16_t)x));
        assert(y >= last && y - x <= 512 && x - y <= 512);
        last = y;
    }
    for (int i = 0; i <= UINT8_MAX; ++i)
        assert(demo_g711_alaw_encode_sample(demo_g711_alaw_decode_sample((uint8_t)i)) == i);
}

static void playout(void)
{
    for (unsigned recover = 0; recover <= 1; ++recover) {
        dev_playout_t p;
        dev_playout_init(&p);
        p.recover_from_arrival_gap = recover;
        assert(dev_playout_target_ms(&p) == 100);
        assert(!dev_playout_should_start(&p, 20, 1, 16, UINT32_MAX - 79));
        assert(!dev_playout_should_start(&p, 20, 1, 16, 119));
        assert(dev_playout_should_start(&p, 20, 1, 16, 120));
        dev_playout_observe(&p, UINT32_MAX - 19, 20, UINT32_MAX - 199);
        dev_playout_underrun(&p);
        dev_playout_observe(&p, 0, 20, 0);
        assert(p.underruns == 1 && p.timing_resets == 0);
        assert(dev_playout_target_ms(&p) == (recover ? 200u : 120u));
        dev_playout_observe(&p, 5000, 20, 24);
        assert(p.timing_resets == 1 && p.jitter_q8 == 0);
        assert(dev_playout_should_start(&p, 40, 12, 16, 25));
    }
}

static void video(void)
{
    uint8_t packed[8 * 6 * 2 + 8];
    for (unsigned i = 0; i < sizeof(packed); ++i) packed[i] = (uint8_t)i;
    assert(!xt_yuyv_square(packed, 8, 6, 10));
    assert(!xt_yuyv_square(packed, 8, 6, 6));
    assert(xt_yuyv_square(packed, 8, 6, 4));
    for (unsigned row = 0; row < 4; ++row)
        for (unsigned col = 0; col < 8; ++col)
            assert(packed[row * 8 + col] == (row + 1) * 16 + 4 + col);
    for (unsigned i = 32; i < sizeof(packed); ++i) assert(packed[i] == i);
    for (unsigned fps = 8; fps <= 12; fps += 4) {
        xt_frame_rate_t rate;
        const uint32_t start = UINT32_MAX - 536;
        xt_frame_rate_reset(&rate, start);
        for (unsigned i = 0; i < fps * 60; ++i) {
            assert(xt_frame_rate_due(&rate, start + i * 1000 / fps));
            xt_frame_tx_advance(&rate, rate.next, fps);
        }
        assert(rate.next - start == 60000u);
        uint32_t stalled = rate.next + 400;
        xt_frame_tx_advance(&rate, stalled, fps);
        assert(!xt_frame_rate_due(&rate, stalled));
        assert(rate.next - stalled == 1000u / fps);
        xt_frame_tx_advance(&rate, stalled, 0);
        assert(rate.next - stalled == 1000u / fps);
    }
}

int main(void)
{
    alaw();
    playout();
    video();
    puts("terminal media OK");
}
