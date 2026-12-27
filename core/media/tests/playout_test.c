// SPDX-License-Identifier: MIT
#include "av_sync.h"
#include "jitter.h"
#include "plc.h"
#include "xiaotai/media.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "%d: %s\n", __LINE__, #test); exit(1); } } while (0)

static JitterFrame packet(unsigned i)
{
    static uint8_t data[128];
    data[i] = (uint8_t)i;
    return (JitterFrame){.seq = (uint16_t)(65530u + i), .media_ms = i * 20u - 200u,
                         .data = &data[i], .size = 1};
}

static bool lost(unsigned i, unsigned percent)
{
    return i % 20 >= 20 - percent / 5;
}

/* Independent local and media origins. A burst delays two frames until
 * after their successor. Drive the consumer even during complete loss. */
static void replay(unsigned percent, bool timestamps)
{
    Jitter q;
    xt_jitter_init(&q, timestamps);
    JitterFrame out;
    unsigned next = 0, peak = 0;
    for (unsigned t = 0; t < 2300 && next < 100; ++t) {
        uint32_t now = t - 300u;
        for (unsigned i = 0; i < 100; ++i) {
            unsigned delay = (i == 12 || i == 14) ? 35 : 0;
            if (t != i * 20 + delay || lost(i, percent)) continue;
            JitterFrame f = packet(i);
            if (timestamps) f.seq = 0;
            CHECK(xt_jitter_push(&q, f, now));
        }
        CHECK(q.stats.target_ms >= 40 && q.stats.target_ms <= 160);
        if (peak < q.stats.target_ms) peak = q.stats.target_ms;
        JitterResult result = xt_jitter_pop(&q, now, &out);
        if (result == XT_JITTER_WAIT) continue;
        if (lost(next, percent)) CHECK(result == XT_JITTER_MISSING);
        else {
            CHECK(result == XT_JITTER_PLAY);
            CHECK(out.size == 1 && *out.data == next && out.media_ms == packet(next).media_ms);
        }
        ++next;
    }
    CHECK(next == 100 && q.stats.received == 100 - percent);
    CHECK(q.stats.played == 100 - percent && q.stats.underrun == percent);
    CHECK(!q.stats.late_drop && !q.stats.overflow_drop && q.stats.reordered == 2);
    CHECK(peak > 40 && q.stats.target_ms == 40);
}

static void edges(void)
{
    Jitter q;
    JitterFrame out;
    xt_jitter_init(&q, true);
    CHECK(!xt_jitter_push(&q, (JitterFrame){0}, 0));
    CHECK(xt_jitter_push(&q, packet(0), 0));
    JitterFrame bad = packet(1);
    ++bad.media_ms;
    CHECK(xt_jitter_push(&q, bad, 20));
    CHECK(!xt_jitter_push(&q, packet(1), 20) && q.stats.duplicates == 1);
    CHECK(xt_jitter_pop(&q, 40, &out) == XT_JITTER_PLAY);
    CHECK(xt_jitter_pop(&q, 60, &out) == XT_JITTER_PLAY);
    xt_jitter_init(&q, false);
    CHECK(xt_jitter_pop(&q, 0, &out) == XT_JITTER_WAIT);
    CHECK(xt_jitter_push(&q, packet(1), 0));
    CHECK(xt_jitter_push(&q, packet(0), 1));
    CHECK(!xt_jitter_push(&q, packet(0), 2) && q.stats.duplicates == 1);
    CHECK(xt_jitter_pop(&q, 39, &out) == XT_JITTER_WAIT);
    CHECK(xt_jitter_pop(&q, 40, &out) == XT_JITTER_PLAY && *out.data == 0);
    CHECK(!xt_jitter_push(&q, packet(0), 41) && q.stats.late_drop == 1);
    CHECK(xt_jitter_pop(&q, 60, &out) == XT_JITTER_PLAY && *out.data == 1);
    CHECK(xt_jitter_pop(&q, 80, &out) == XT_JITTER_MISSING);
    CHECK(!xt_jitter_push(&q, packet(2), 81) && q.stats.late_drop == 2);
    CHECK(xt_jitter_push(&q, packet(3), 400) && q.stats.target_ms == 160);
    xt_jitter_init(&q, false);
    for (unsigned i = 0; i < XT_JITTER_SLOTS; ++i) CHECK(xt_jitter_push(&q, packet(i), 0));
    CHECK(!xt_jitter_push(&q, packet(XT_JITTER_SLOTS), 1) && q.stats.overflow_drop == 1);
    for (unsigned i = 0; i < XT_JITTER_SLOTS; ++i)
        CHECK(xt_jitter_pop(&q, 500, &out) == XT_JITTER_PLAY && *out.data == i);
}

static void conceal(unsigned samples, bool alaw)
{
    Plc p;
    int16_t pcm[320];
    uint8_t codes[320];
    CHECK(xt_plc_init(&p, samples));
    xt_plc_frame(&p, NULL, NULL, pcm);
    for (unsigned i = 0; i < samples; ++i) CHECK(pcm[i] == 0);
    for (unsigned i = 0; i < samples; ++i) {
        pcm[i] = INT16_MAX;
        codes[i] = 0xaa;
    }
    xt_plc_frame(&p, alaw ? NULL : pcm, alaw ? codes : NULL, pcm);
    int last = alaw ? 32256 : INT16_MAX;
    CHECK(pcm[samples - 1] == last);
    for (unsigned n = 0; n < 8; ++n) {
        xt_plc_frame(&p, NULL, NULL, pcm);
        if (!n) CHECK(pcm[0] == last && pcm[samples - 1] > 0 && pcm[samples - 1] < last);
        for (unsigned i = 0; i < samples; ++i) {
            CHECK(pcm[i] <= last && pcm[i] >= 0 && last - pcm[i] < 128);
            last = pcm[i];
        }
    }
    CHECK(last == 0);
    for (unsigned i = 0; i < samples; ++i) pcm[i] = INT16_MIN;
    xt_plc_frame(&p, pcm, NULL, pcm);
    for (unsigned i = 0; i < samples; ++i) {
        CHECK(pcm[i] <= last && last - pcm[i] <= 1024);
        last = pcm[i];
    }
    CHECK(last == INT16_MIN);
    xt_plc_frame(&p, NULL, NULL, pcm);
    last = pcm[samples - 1];
    for (unsigned i = 0; i < samples; ++i) codes[i] = 0xaa;
    xt_plc_frame(&p, NULL, codes, pcm);
    CHECK(pcm[0] == last && pcm[samples - 1] == 32256);
}

static void sync_clock(void)
{
    AvSync s = {.early_ms = 10, .late_ms = 60};
    AvDecision d = xt_av_sync(&s, UINT32_MAX - 9, 20);
    CHECK(d.action == XT_AV_WAIT && d.drift_ms == 30 && d.wait_ms == 20);
    CHECK(xt_av_sync(&s, 10, 20).action == XT_AV_RENDER);
    CHECK(xt_av_sync(&s, 20, 20).action == XT_AV_RENDER);
    CHECK(xt_av_sync(&s, 30, UINT32_MAX - 29).action == XT_AV_RENDER);
    d = xt_av_sync(&s, 31, UINT32_MAX - 29);
    CHECK(d.action == XT_AV_DROP_LATE && d.drift_ms == -61 && !d.wait_ms);
    CHECK(s.rendered == 3 && s.waited == 1 && s.dropped == 1);
}

static void accounted(const Jitter *q)
{
    const JitterStats *s = &q->stats;
    CHECK(s->received == s->played + q->count + s->duplicates + s->late_drop + s->overflow_drop);
}

/* Push in actual arrival order, polling independently every millisecond. */
static void network(unsigned step, bool burst, bool timestamps)
{
    Jitter q;
    xt_jitter_init(&q, timestamps);
    unsigned total = step ? 200 : 4000;
    unsigned peak = 0, tail = 0, first = total;
    for (unsigned t = 0; t < total * 20 + 500; ++t) {
        for (unsigned lag = 0; lag <= 11 && lag <= t / 20; ++lag) {
            unsigned i = t / 20 - lag;
            unsigned delay = step ? (i >= 10 && (!burst || i < 13) ? step : 0) : i / 20;
            if (i >= total || t != i * 20 + delay) continue;
            JitterFrame f = packet(i % 100);
            f.seq = (uint16_t)(65530u + i);
            f.media_ms = timestamps ? i * 20 - 300u : 0;
            xt_jitter_push(&q, f, t);
            if (q.stats.target_ms > peak) peak = q.stats.target_ms;
        }
        JitterFrame out;
        if (xt_jitter_pop(&q, t, &out) == XT_JITTER_PLAY) {
            unsigned index = (uint16_t)(out.seq - 65530u);
            if (index >= 10 && first == total) {
                first = index;
                if (step && !burst) CHECK(t <= 200 + step + 40);
            }
            if (index >= total - 100) ++tail;
        }
    }
    CHECK(tail == 100 && !q.count);
    CHECK(!step || peak >= 40 + step);
    CHECK(first <= 12 || (burst && first == 13));
    CHECK(q.stats.played >= total - 3);
    if (!step) CHECK(q.stats.played == total);
    accounted(&q);
}

static void talkspurts(bool timestamps)
{
    Jitter q;
    xt_jitter_init(&q, timestamps);
    for (unsigned t = 0; t < 1400; ++t) {
        if (t % 20 == 0 && (t < 400 || (t >= 900 && t < 1300))) {
            unsigned i = t < 400 ? t / 20 : (t - 500) / 20;
            JitterFrame f = packet(i);
            f.media_ms = timestamps ? t - 200u + (i % 2 ? 1u : UINT32_MAX) + (i >= 20 ? 5u : 0u) : 0;
            CHECK(xt_jitter_push(&q, f, t));
            CHECK(q.stats.target_ms == 40);
        }
        JitterFrame out;
        if (xt_jitter_pop(&q, t, &out) == XT_JITTER_PLAY) CHECK(*out.data == q.stats.played - 1);
    }
    CHECK(q.stats.played == 40);
    accounted(&q);
}

static void no_sender_clock(void)
{
    Jitter q;
    xt_jitter_init(&q, false);
    for (unsigned i = 0; i < 102; ++i) {
        if (i < 100 && !lost(i, 5)) {
            JitterFrame f = packet(i);
            f.media_ms = 0;
            CHECK(xt_jitter_push(&q, f, i * 20));
            CHECK(q.stats.target_ms == 40);
        }
        JitterFrame out;
        xt_jitter_pop(&q, i * 20, &out);
    }
    CHECK(q.stats.played == 95 && q.stats.underrun == 5);
    accounted(&q);
}

static void invalid_inputs(void)
{
    Jitter q = {0};
    JitterFrame f = packet(0);
    xt_jitter_init(NULL, false);
    CHECK(!xt_jitter_push(NULL, f, 0) && !xt_jitter_push(&q, f, 0));
    CHECK(xt_jitter_pop(NULL, 0, &f) == XT_JITTER_WAIT);
    xt_jitter_init(&q, false);
    CHECK(xt_jitter_push(&q, f, 0));
    CHECK(xt_jitter_pop(&q, 40, NULL) == XT_JITTER_WAIT && q.count == 1);
    CHECK(!xt_alaw_slice(NULL, &f) && !xt_alaw_slice(&f, NULL) && !xt_alaw_slice(&f, &f));
    Plc p = {0};
    int16_t sample = 123;
    CHECK(!xt_plc_init(NULL, 160));
    xt_plc_frame(NULL, NULL, NULL, &sample);
    xt_plc_frame(&p, NULL, NULL, &sample);
    p.samples = 321;
    xt_plc_frame(&p, NULL, NULL, &sample);
    CHECK(xt_plc_init(&p, 320));
    xt_plc_frame(&p, NULL, NULL, NULL);
    CHECK(!xt_plc_init(&p, 0) && !p.samples && sample == 123);
    CHECK(xt_av_sync(NULL, 0, 100).action == XT_AV_RENDER);
    AvSync empty = {0};
    CHECK(xt_av_sync(&empty, 0, 100).action == XT_AV_RENDER);
}

static void jumps(void)
{
    AvSync s = {.early_ms = 10, .late_ms = 60};
    CHECK(xt_av_sync(&s, 0, INT32_MAX).action == XT_AV_RENDER);
    CHECK(xt_av_sync(&s, 0, 0x80000000u).action == XT_AV_RENDER);
    CHECK(xt_av_sync(&s, 0, 50000).action == XT_AV_RENDER);
    AvDecision d = xt_av_sync(&s, 1, 401);
    CHECK(d.action == XT_AV_WAIT && d.wait_ms <= 100);
    for (unsigned i = 0; i < 5; ++i) d = xt_av_sync(&s, 1, 401);
    CHECK(d.action == XT_AV_RENDER && !d.wait_ms);
    CHECK(xt_av_sync(&s, 2, 401).action == XT_AV_WAIT);
}

int main(void)
{
    for (unsigned mode = 0; mode < 2; ++mode) {
        network(60, false, mode != 0);
        network(100, false, mode != 0);
        network(120, false, mode != 0);
        network(60, true, mode != 0);
        network(100, true, mode != 0);
        network(0, false, mode != 0);
        talkspurts(mode != 0);
    }
    no_sender_clock();
    jumps();
    invalid_inputs();
    const unsigned rates[] = {0, 5, 10, 20};
    for (unsigned i = 0; i < 4; ++i) {
        replay(rates[i], false);
        replay(rates[i], true);
    }
    edges();
    Plc p;
    CHECK(!xt_plc_init(&p, 321));
    conceal(160, false);
    conceal(320, false);
    conceal(160, true);
    conceal(320, true);
    uint8_t bytes[350];
    JitterFrame f = {.data = bytes, .size = sizeof(bytes), .media_ms = UINT32_MAX - 9, .seq = UINT16_MAX};
    JitterFrame part;
    CHECK(xt_alaw_slice(&f, &part) && part.size == 160 && part.data == bytes);
    CHECK(xt_alaw_slice(&f, &part) && part.media_ms == 10 && part.seq == 0);
    CHECK(xt_alaw_slice(&f, &part) && part.size == 30 && part.data == bytes + 320);
    CHECK(!xt_alaw_slice(&f, &part));
    sync_clock();
    puts("media playout replay passed");
    return 0;
}
