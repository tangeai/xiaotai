// SPDX-License-Identifier: MIT
#include "jitter.h"
#include "plc.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); exit(1); } } while (0)

static JitterFrame packet(unsigned i)
{
    static const uint8_t data = 1;
    return (JitterFrame){.data = &data, .size = 1, .seq = (uint16_t)(65534u + i),
                         .media_ms = i * 20u - 40u};
}

static void limits(void)
{
    Jitter q;
    JitterFrame out;
    CHECK(!xt_jitter_snapshot(NULL).target_depth);
    xt_jitter_init(&q, false);
    CHECK(xt_jitter_pop(&q, 0, &out) == XT_JITTER_WAIT);
    CHECK(xt_jitter_push(&q, packet(1), 0));
    CHECK(xt_jitter_push(&q, packet(0), 1));
    CHECK(!xt_jitter_push(&q, packet(1), 2));
    for (unsigned i = 2; i < XT_JITTER_SLOTS; ++i)
        CHECK(xt_jitter_push(&q, packet(i), i * 20 - 20));
    CHECK(!xt_jitter_push(&q, packet(XT_JITTER_SLOTS), XT_JITTER_SLOTS * 20));
    JitterSnapshot s = xt_jitter_snapshot(&q);
    CHECK(s.current_depth == XT_JITTER_SLOTS && s.enqueued == s.current_depth);
    CHECK(s.duplicate == 1 && s.reordered == 1 && s.overflow_drop == 1);
    for (unsigned i = 0; i < XT_JITTER_SLOTS; ++i) {
        CHECK(xt_jitter_pop(&q, (XT_JITTER_SLOTS + i) * 20, &out) == XT_JITTER_PLAY);
        CHECK(out.seq == packet(i).seq);
        if (!i) CHECK(!xt_jitter_push(&q, packet(0), XT_JITTER_SLOTS * 20));
    }
    CHECK(xt_jitter_pop(&q, 2 * XT_JITTER_SLOTS * 20, &out) == XT_JITTER_MISSING);
    s = xt_jitter_snapshot(&q);
    CHECK(s.late_drop == 1 && s.popped == s.enqueued && s.plc_needed == 1);
    xt_jitter_init(&q, true);
    CHECK(xt_jitter_push(&q, packet(0), 0));
    xt_jitter_init(&q, true);
    s = xt_jitter_snapshot(&q);
    CHECK(!s.current_depth && !s.enqueued && !s.plc_needed && s.target_depth == 2);
}

static uint32_t draw(uint32_t *state)
{
    *state = *state * 1664525u + 1013904223u;
    return *state >> 8;
}

/* Sample without replacement for exact loss rates. Leave a jitter-free tail
 * for slow release and keep the first packet as the playout anchor. */
static void replay(unsigned percent, bool timestamps)
{
    enum { N = 400, NOISY = 320 };
    unsigned arrival[N], remaining = N * percent / 100;
    uint32_t seed = 728;
    for (unsigned i = 0; i < N; ++i) {
        bool lost = i && draw(&seed) % (N - i) < remaining;
        remaining -= lost;
        unsigned delay = i && i < NOISY ? draw(&seed) % 36 : 0;
        arrival[i] = lost ? UINT32_MAX : i * 20 + delay;
    }
    CHECK(!remaining);
    Jitter q;
    xt_jitter_init(&q, timestamps);
    unsigned next = 0, peak = 0;
    for (unsigned t = 0; t < N * 20 + 200 && next < N; ++t) {
        /* Delay is below two frames, so only two send slots can arrive. */
        unsigned slot = t / 20;
        for (unsigned i = slot ? slot - 1 : 0; i <= slot && i < N; ++i) {
            if (arrival[i] != t) continue;
            JitterFrame f = packet(i);
            if (timestamps) f.seq = 0;
            CHECK(xt_jitter_push(&q, f, t));
        }
        JitterSnapshot s = xt_jitter_snapshot(&q);
        CHECK(s.current_depth <= XT_JITTER_SLOTS && s.enqueued == s.popped + s.current_depth);
        CHECK(s.target_depth >= 2 && s.target_depth <= 8);
        if (peak < s.target_depth) peak = s.target_depth;
        JitterFrame out;
        JitterResult r = xt_jitter_pop(&q, t, &out);
        if (r == XT_JITTER_WAIT) continue;
        if (arrival[next] == UINT32_MAX) CHECK(r == XT_JITTER_MISSING);
        else CHECK(r == XT_JITTER_PLAY && out.media_ms == packet(next).media_ms);
        ++next;
    }
    JitterSnapshot s = xt_jitter_snapshot(&q);
    CHECK(next == N && s.plc_needed == N * percent / 100 && s.popped + s.plc_needed == N);
    CHECK(peak > 2 && s.target_depth == 2 && s.reordered && !s.current_depth);
}

static uint64_t energy(const int16_t *pcm, unsigned n)
{
    uint64_t sum = 0;
    for (unsigned i = 0; i < n; ++i) sum += (uint64_t)(pcm[i] * pcm[i]);
    return sum;
}

static void conceal(bool alaw)
{
    enum { N = XIAOTAI_MEDIA_NET_FRAME };
    Plc p;
    int16_t pcm[N], out[N] = {123};
    uint8_t codes[N], roundtrip[N];
    CHECK(xt_plc_init(&p, N));
    for (unsigned i = 0; i < N; ++i) pcm[i] = i % 40 < 20 ? 12000 : -12000;
    xiaotai_media_alaw_encode(pcm, N, codes);
    CHECK(!xt_plc_frame_checked(NULL, pcm, NULL, N, out, N));
    CHECK(!xt_plc_frame_checked(&p, pcm, NULL, 0, out, N));
    CHECK(!xt_plc_frame_checked(&p, NULL, codes, N + 1, out, N));
    CHECK(!xt_plc_frame_checked(&p, pcm, codes, N, out, N));
    CHECK(!xt_plc_frame_checked(&p, NULL, NULL, N, out, N));
    CHECK(!xt_plc_frame_checked(&p, pcm, NULL, N, NULL, N));
    CHECK(!xt_plc_frame_checked(&p, pcm, NULL, N, out, N - 1));
    CHECK(!p.valid && out[0] == 123);
    CHECK(xt_plc_frame_checked(&p, alaw ? NULL : pcm, alaw ? codes : NULL, N, out, N));
    xiaotai_media_alaw_encode(out, N, roundtrip);
    for (unsigned i = 0; i < N; ++i) CHECK(roundtrip[i] == codes[i]);
    uint64_t previous = energy(out, N);
    for (unsigned i = 0; i < 7; ++i) {
        int16_t tail = out[N - 1];
        CHECK(xt_plc_frame_checked(&p, NULL, NULL, 0, out, N));
        uint64_t current = energy(out, N);
        CHECK(out[0] == tail && current <= previous);
        if (!i) CHECK(current > previous / 2);
        if (i >= 5) CHECK(!current);
        previous = current;
    }
    CHECK(xt_plc_frame_checked(&p, alaw ? NULL : pcm, alaw ? codes : NULL, N, out, N));
    int16_t full = alaw ? xiaotai_media_alaw_decode_sample(codes[N / 4]) : pcm[N / 4];
    CHECK(!out[0] && out[1] > 0 && out[1] < full && out[N / 4] == full);
    CHECK(xt_plc_init(&p, N) && xt_plc_frame_checked(&p, NULL, NULL, 0, out, N));
    CHECK(!energy(out, N));
}

int main(void)
{
    limits();
    for (unsigned mode = 0; mode < 2; ++mode) {
        for (unsigned loss = 5; loss <= 20; loss *= 2) replay(loss, mode != 0);
        conceal(mode != 0);
    }
    return 0;
}
