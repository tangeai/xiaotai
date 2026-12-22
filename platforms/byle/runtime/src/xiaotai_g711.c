/* G.711 A-law (Sun reference algorithm). */
#include <modules/g711.h>

static int16_t search_segment(int16_t value, const int16_t *table, int size)
{
    for (int i = 0; i < size; ++i) {
        if (value <= table[i]) return (int16_t)i;
    }
    return (int16_t)size;
}

uint8_t linear2alaw(int16_t pcm)
{
    static const int16_t segment_end[8] =
        {0x1F, 0x3F, 0x7F, 0xFF, 0x1FF, 0x3FF, 0x7FF, 0xFFF};
    int16_t value = (int16_t)(pcm >> 3);
    int16_t mask;
    if (value >= 0) {
        mask = 0xD5;
    } else {
        mask = 0x55;
        value = (int16_t)(-value - 1);
        if (value < 0) value = 0x0FFF;
    }
    int16_t segment = search_segment(value, segment_end, 8);
    if (segment >= 8) return (uint8_t)(0x7F ^ mask);
    uint8_t encoded = (uint8_t)((uint8_t)segment << 4);
    if (segment < 2) {
        encoded |= (uint8_t)((value >> 1) & 0x0F);
    } else {
        encoded |= (uint8_t)((value >> segment) & 0x0F);
    }
    return (uint8_t)(encoded ^ mask);
}

int16_t alaw2linear(uint8_t alaw)
{
    alaw ^= 0x55;
    int16_t value = (int16_t)((alaw & 0x0F) << 4);
    int16_t segment = (int16_t)((alaw & 0x70) >> 4);
    switch (segment) {
    case 0:
        value += 8;
        break;
    case 1:
        value += 0x108;
        break;
    default:
        value += 0x108;
        value = (int16_t)(value << (segment - 1));
        break;
    }
    return (alaw & 0x80) ? value : (int16_t)-value;
}
