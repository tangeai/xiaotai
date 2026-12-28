// SPDX-License-Identifier: MIT
/* G.711 A-law by table look-up (xiaotai/media.h), unchanged from 2.x
 * sdk/xiaotai_media/src/g711.c. The decode table holds the 256 interval
 * centres of the standard; the encoder finds the segment of the 11-bit
 * magnitude in a 128-entry table and takes the four mantissa bits below the
 * segment's leading one. Test core_media checks the reference values. */
#include "xiaotai/media.h"
#include "xiaotai/media_frame.h"
#include "../stream/alaw_framer.h"

/* Interval centre of every code, already XOR-ed with the even-bit mask 0x55
 * of the line format. */
static const int16_t s_alaw_to_linear[256] = {
    -5504, -5248, -6016, -5760, -4480, -4224, -4992, -4736,
    -7552, -7296, -8064, -7808, -6528, -6272, -7040, -6784,
    -2752, -2624, -3008, -2880, -2240, -2112, -2496, -2368,
    -3776, -3648, -4032, -3904, -3264, -3136, -3520, -3392,
    -22016, -20992, -24064, -23040, -17920, -16896, -19968, -18944,
    -30208, -29184, -32256, -31232, -26112, -25088, -28160, -27136,
    -11008, -10496, -12032, -11520, -8960, -8448, -9984, -9472,
    -15104, -14592, -16128, -15616, -13056, -12544, -14080, -13568,
    -344, -328, -376, -360, -280, -264, -312, -296,
    -472, -456, -504, -488, -408, -392, -440, -424,
    -88, -72, -120, -104, -24, -8, -56, -40,
    -216, -200, -248, -232, -152, -136, -184, -168,
    -1376, -1312, -1504, -1440, -1120, -1056, -1248, -1184,
    -1888, -1824, -2016, -1952, -1632, -1568, -1760, -1696,
    -688, -656, -752, -720, -560, -528, -624, -592,
    -944, -912, -1008, -976, -816, -784, -880, -848,
    5504, 5248, 6016, 5760, 4480, 4224, 4992, 4736,
    7552, 7296, 8064, 7808, 6528, 6272, 7040, 6784,
    2752, 2624, 3008, 2880, 2240, 2112, 2496, 2368,
    3776, 3648, 4032, 3904, 3264, 3136, 3520, 3392,
    22016, 20992, 24064, 23040, 17920, 16896, 19968, 18944,
    30208, 29184, 32256, 31232, 26112, 25088, 28160, 27136,
    11008, 10496, 12032, 11520, 8960, 8448, 9984, 9472,
    15104, 14592, 16128, 15616, 13056, 12544, 14080, 13568,
    344, 328, 376, 360, 280, 264, 312, 296,
    472, 456, 504, 488, 408, 392, 440, 424,
    88, 72, 120, 104, 24, 8, 56, 40,
    216, 200, 248, 232, 152, 136, 184, 168,
    1376, 1312, 1504, 1440, 1120, 1056, 1248, 1184,
    1888, 1824, 2016, 1952, 1632, 1568, 1760, 1696,
    688, 656, 752, 720, 560, 528, 624, 592,
    944, 912, 1008, 976, 816, 784, 880, 848,
};

/* Segment (exponent) of an 11-bit magnitude, indexed by magnitude >> 4:
 * segment 0 and 1 are 16 wide, segment n >= 2 starts at 16 << (n - 1). */
static const uint8_t s_segment[128] = {
    0, 1, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 4, 4, 4, 4,
    5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
    6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
    6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
    7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7,
    7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7,
    7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7,
    7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7,
};

uint8_t xiaotai_media_alaw_encode_sample(int16_t pcm)
{
    /* Negative values use the one's complement, so the code is symmetric
     * around -0.5 of the 12-bit scale, as the standard defines it. */
    const int32_t value = pcm;
    const uint32_t magnitude = (uint32_t)(value < 0 ? ~value : value) >> 4; /* 0..2047 */
    const uint32_t segment = s_segment[magnitude >> 4];
    const uint32_t mantissa = (segment ? magnitude >> (segment - 1U) : magnitude) & 0x0FU;
    uint32_t code = segment << 4 | mantissa;
    if (value >= 0) code |= 0x80U;
    return (uint8_t)(code ^ 0x55U);
}

int16_t xiaotai_media_alaw_decode_sample(uint8_t code) { return s_alaw_to_linear[code]; }

void xiaotai_media_alaw_encode(const int16_t *pcm, size_t samples, uint8_t *alaw)
{
    for (size_t i = 0; i < samples; ++i) alaw[i] = xiaotai_media_alaw_encode_sample(pcm[i]);
}

void xiaotai_media_alaw_decode(const uint8_t *alaw, size_t size, int16_t *pcm)
{
    for (size_t i = 0; i < size; ++i) pcm[i] = s_alaw_to_linear[alaw[i]];
}

typedef struct {
    xiaotai_pcma_slice_sink_t sink;
    void *context;
    xiaotai_frame_result_t result;
} PcmaPacket;

static bool deliver_slice(void *context, const uint8_t *bytes, size_t size, uint32_t ms)
{
    PcmaPacket *packet = context;
    const xiaotai_media_frame_t slice = {
        .format = XIAOTAI_FRAME_PCMA, .data = bytes, .size = size, .timestamp_ms = ms};
    packet->result = packet->sink(packet->context, &slice);
    return packet->result == XIAOTAI_FRAME_OK;
}

xiaotai_frame_result_t xiaotai_media_split_pcma_downlink(const uint8_t *data, size_t size,
                                                         uint32_t timestamp_ms,
                                                         xiaotai_pcma_slice_sink_t sink, void *context)
{
    _Static_assert(XT_ALAW_PACKET_MAX == XIAOTAI_PCMA_DOWN_PACKET_MAX &&
                   XT_ALAW_FRAME_MAX == XIAOTAI_PCMA_DOWN_MAX, "PCMA framer bounds");
    if (!sink) return XIAOTAI_FRAME_INVALID;
    PcmaPacket packet = {.sink = sink, .context = context, .result = XIAOTAI_FRAME_INVALID};
    xt_alaw_packet(data, size, XIAOTAI_PCMA_DOWN_MAX, timestamp_ms, deliver_slice, &packet);
    return packet.result;
}
