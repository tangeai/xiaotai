// SPDX-License-Identifier: MIT
#include "xiaotai/terminal/record_wave.h"
#include "xiaotai/terminal/record_actions.h"
#include "record_level.h"
#include "record_ogg.h"
#include <assert.h>
#include <string.h>

/* All decisions use immutable snapshots. Never upload on recovery and never
 * confirm a destructive dialog with the physical key. */
static void controls(void)
{
    xt_record_control_t view = {.state = XT_PHASE_IDLE};
    assert(xt_record_action(&view, XT_INPUT_SEND, true, false, false) == XT_RECORD_NONE);
    view.state = XT_PHASE_PREPARE;
    assert(xt_record_action(&view, XT_INPUT_FINISH, false, false, false) == XT_RECORD_NONE);
    assert(xt_record_action(&view, XT_INPUT_FINISH, true, false, false) == XT_RECORD_UPLOAD);
    view.state = XT_PHASE_CAPTURING;
    assert(xt_record_action(&view, XT_INPUT_PAUSE, false, false, false) == XT_RECORD_PAUSE);
    assert(xt_record_action(&view, XT_INPUT_RESUME, false, false, false) == XT_RECORD_NONE);
    assert(xt_record_action(&view, XT_INPUT_FINISH, true, true, false) == XT_RECORD_NONE);
    view.state = XT_PHASE_PAUSED;
    assert(xt_record_action(&view, XT_INPUT_RESUME, false, false, false) == XT_RECORD_RESUME);
    assert(xt_record_action(&view, XT_INPUT_FINISH, false, false, false) == XT_RECORD_UPLOAD);
    view.state = XT_PHASE_PENDING;
    view.retry = true;
    assert(xt_record_action(&view, XT_INPUT_BACK, false, false, false) == XT_RECORD_CLOSE);
    assert(xt_record_action(&view, XT_INPUT_SEND, false, false, false) == XT_RECORD_RETRY);
    assert(xt_record_action(&view, XT_INPUT_SEND, false, false, true) == XT_RECORD_NONE);
    assert(xt_record_action(&view, XT_INPUT_DISCARD, false, false, false) == XT_RECORD_CONFIRM);
    view.state = XT_PHASE_DAMAGED;
    view.retry = false;
    assert(xt_record_action(&view, XT_INPUT_DISCARD, false, false, false) == XT_RECORD_CONFIRM);
    view.confirm = true;
    assert(xt_record_action(&view, XT_INPUT_DISCARD_YES, true, false, false) == XT_RECORD_NONE);
    assert(xt_record_action(&view, XT_INPUT_DISCARD_NO, false, false, false) == XT_RECORD_KEEP);
    assert(xt_record_action(&view, XT_INPUT_DISCARD_YES, false, false, false) == XT_RECORD_DELETE);
    for (int state = XT_PHASE_IDLE; state <= XT_PHASE_DAMAGED; ++state) {
        view.state = state;
        for (int action = XT_INPUT_SEND; action <= XT_INPUT_FINISH; ++action)
            assert(xt_record_action(&view, action, true, false, false) != XT_RECORD_DELETE);
    }
}

static void graph(void)
{
    int16_t pcm[REC_FRAME];
    for (int i = 0; i < (int)REC_FRAME; ++i) pcm[i] = 2048;
    assert(xt_wave_energy(pcm) == 0 && xt_wave_level(0) == 0);
    for (int i = 0; i < (int)REC_FRAME; ++i) pcm[i] = (i & 1) ? INT16_MIN : INT16_MAX;
    assert(xt_wave_level(xt_wave_energy(pcm)) > 90);

    xt_wave_t g = {0};
    xt_wave_damage_t d;
    uint8_t peaks[XT_WAVE_COLUMNS + 4] = {0};
    xt_wave_samples_t v = {.wave = peaks, .recording = true, .wave_tick = 1};
    assert(!xt_wave_update(&g, &v, &d));
    v.count = sizeof(peaks);
    assert(xt_wave_update(&g, &v, &d) && !d.extent);
    unsigned old = g.phase;
    peaks[sizeof(peaks) - 1] = 100;
    ++v.wave_tick;
    v.elapsed_ms = 50;
    assert(!xt_wave_update(&g, &v, &d));
    v.elapsed_ms = 240;
    assert(xt_wave_update(&g, &v, &d) && g.height[XT_WAVE_COLUMNS - 1] == 24);
    assert(old != g.phase && d.extent == 24);
    peaks[sizeof(peaks) - 1] = 0;
    for (unsigned i = 0; i < XT_WAVE_COLUMNS; ++i) {
        ++v.wave_tick;
        v.elapsed_ms += 240;
        old = g.phase;
        assert(xt_wave_update(&g, &v, &d));
        assert(g.phase != old);
        assert(g.height[XT_WAVE_COLUMNS - 1] == 0);
        if (!i) assert(g.height[XT_WAVE_COLUMNS - 2] == 24);
    }
    assert(!g.height[0] && d.extent == 24);
    assert(!xt_wave_update(&g, &v, &d));
    v.recording = false;
    ++v.wave_tick;
    v.elapsed_ms += 2000;
    assert(!xt_wave_update(&g, &v, &d));
    v.recording = true;
    assert(xt_wave_update(&g, &v, &d) && !d.extent);
}

static uint32_t word(const uint8_t *data)
{
    return data[0] | (uint32_t)data[1] << 8 | (uint32_t)data[2] << 16 | (uint32_t)data[3] << 24;
}

static void stream(unsigned frames)
{
    static uint8_t packets[REC_BYTES * (REC_CLIP + 1)], page[REC_OGG_MAX];
    const uint32_t serial = 123;
    size_t total = 0;
    unsigned first = 0, last = 0, index = 0;
    for (unsigned at = 0; at < frames; at += REC_CLIP) {
        unsigned n = frames - at > REC_CLIP ? REC_CLIP : frames - at;
        bool end = at + n == frames;
        size_t bytes = rec_stream_piece(page, sizeof(page), packets, at, n, serial, end);
        assert(bytes && bytes == rec_piece_size(n, at, end));
        assert(!rec_stream_piece(page, bytes - 1, packets, at, n, serial, end));
        assert(rec_piece_valid(page, bytes, n, serial, at, end));
        total += bytes;
        for (size_t off = 0; off < bytes;) {
            uint8_t *p = page + off;
            assert(bytes - off >= 27 && !memcmp(p, "OggS", 4));
            assert(word(p + 14) == serial && word(p + 18) == index++);
            if (p[5] & 2) first++;
            if (p[5] & 4) {
                last++;
                assert(end && word(p + 6) == frames * 960 + REC_DRAIN_SAMPLES * 3);
            }
            size_t span = 27 + p[26];
            assert(span <= bytes - off);
            for (unsigned i = 0; i < p[26]; ++i) span += p[27 + i];
            assert(span <= bytes - off);
            off += span;
        }
        page[bytes - 1] ^= 1;
        assert(!rec_piece_valid(page, bytes, n, serial, at, end));
    }
    assert(first == 1 && last == 1);
    assert(total == rec_stream_size(frames) && rec_ogg_frames(total) == frames);
}

int main(void)
{
    controls();
    graph();
    assert(!rec_stream_size(0));
    assert(!rec_stream_size(REC_MAX_FRAMES + 1));
    assert(!rec_piece_size(51, 0, false));
    assert(!rec_piece_size(50, 1, true));
    stream(1);
    stream(REC_CLIP);
    stream(REC_CLIP + 1);
    stream(6 * 60 * REC_FPS + 17);
    return 0;
}
