// SPDX-License-Identifier: MIT
#pragma once
/* The monochrome fallback has no graphics library. Its 32-byte binding URL
 * exactly fills one version 2-L byte segment (34 data + 10 parity bytes).
 * Fixed mask 0, one module per pixel, four quiet modules on each side. */
#include <stdint.h>
#include <string.h>

#define BIND_QR_SIDE 25U
#define BIND_QR_BORDER 4U
#define BIND_QR_WIDTH (BIND_QR_SIDE + 2U * BIND_QR_BORDER)

static uint8_t qr_multiply(uint8_t a, uint8_t b)
{
    uint8_t result = 0;
    while (b) {
        if (b & 1U) result ^= a;
        a = (uint8_t)((a << 1) ^ ((a & 128U) ? 0x11dU : 0U));
        b >>= 1;
    }
    return result;
}

static void binding_words(const char *code, uint8_t words[44])
{
    static const char prefix[] = "https://xiaotai.chat/bind/";
    _Static_assert(sizeof prefix - 1 + 6 == 32, "version 2-L payload");
    words[0] = 0x42; /* byte mode, then the high nibble of length 32 */
    for (unsigned i = 0; i < 32; ++i) {
        const uint8_t c = (uint8_t)(i < sizeof prefix - 1 ? prefix[i] : code[i - (sizeof prefix - 1)]);
        words[i + 1] |= c >> 4;
        words[i + 2] = (uint8_t)(c << 4);
    }
    /* Reed-Solomon generator for ten error correction codewords. */
    static const uint8_t generator[10] = {216, 194, 159, 111, 199, 94, 95, 113, 157, 193};
    uint8_t *parity = words + 34;
    for (unsigned i = 0; i < 34; ++i) {
        const uint8_t factor = words[i] ^ parity[0];
        memmove(parity, parity + 1, 9);
        parity[9] = 0;
        for (unsigned j = 0; j < 10; ++j) parity[j] ^= qr_multiply(factor, generator[j]);
    }
}

/* Return -1 for data modules. Reflect the three corner patterns onto
 * the top-left finder, with separate copies of the L/0 format string. */
static int binding_pattern(unsigned x, unsigned y)
{
    const unsigned format = 0x77c4U;
    if (x == 6 && y >= 8 && y <= 16) return !(y & 1U);
    if (y == 6 && x >= 8 && x <= 16) return !(x & 1U);
    if (x == 8 && y == 17) return 1;
    if (x == 8 && y <= 8) return (format >> (y < 6 ? y : y - 1)) & 1U;
    if (x == 8 && y >= 18) return (format >> (y - 10)) & 1U;
    if (y == 8 && x < 8) return (format >> (x < 6 ? 14 - x : 8)) & 1U;
    if (y == 8 && x >= 17) return (format >> (24 - x)) & 1U;
    if (x >= 16 && x <= 20 && y >= 16 && y <= 20)
        return x == 16 || x == 20 || y == 16 || y == 20 || (x == 18 && y == 18);
    if (x >= 17 && y < 8) x = 24 - x;
    if (y >= 17 && x < 8) y = 24 - y;
    if (x >= 8 || y >= 8) return -1;
    if (x == 7 || y == 7) return 0;
    return !x || !y || x == 6 || y == 6 || (x >= 2 && x <= 4 && y >= 2 && y <= 4);
}

static void binding_qr(const char *code, uint32_t rows[BIND_QR_SIDE])
{
    uint8_t words[44] = {0};
    binding_words(code, words);
    unsigned bit = 0;
    /* Two columns per stripe, alternating upwards and downwards. */
    for (unsigned stripe = 0; stripe < 12; ++stripe) {
        const unsigned right = 24 - 2 * stripe - (stripe >= 9); /* skip column 6 */
        for (unsigned i = 0; i < BIND_QR_SIDE; ++i) {
            const unsigned y = (stripe & 1U) ? i : 24 - i;
            for (unsigned j = 0; j < 2; ++j) {
                const unsigned x = right - j;
                int dark = binding_pattern(x, y);
                if (dark < 0) {
                    dark = bit < sizeof words * 8U ? (words[bit / 8] >> (7 - bit % 8)) & 1U : 0;
                    dark ^= !((x + y) & 1U);
                    ++bit;
                }
                if (dark) rows[y] |= UINT32_C(1) << x;
            }
        }
    }
    for (unsigned y = 0; y < BIND_QR_SIDE; ++y)
        if (binding_pattern(6, y)) rows[y] |= UINT32_C(1) << 6;
}
