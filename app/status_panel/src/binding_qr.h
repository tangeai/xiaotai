// SPDX-License-Identifier: MIT
#pragma once
/* Monochrome displays use one pixel per module, with four quiet modules.
 * Versions 2-L through 5-L each have one data block and one alignment mark. */
#include <stdint.h>
#include <string.h>

#define BIND_QR_BORDER 4U
#define BIND_QR_MAX_SIDE 37U
#define BIND_QR_MAX_BYTES 106U

typedef struct {
    unsigned side;
    uint8_t rows[BIND_QR_MAX_SIDE][(BIND_QR_MAX_SIDE + 7U) / 8U];
} binding_qr_t;

/* Keep any deployment prefix and replace only a complete endpoint suffix. */
static size_t binding_root_length(const char *base, size_t n)
{
    /* On the single-label host "bind", /qr and /qr/open are short forms.
     * Match the entire trimmed address so other deployment paths survive. */
    if ((n == sizeof "https://bind/qr" - 1U && !memcmp(base, "https://bind/qr", n)) ||
        (n == sizeof "https://bind/qr/open" - 1U && !memcmp(base, "https://bind/qr/open", n)))
        return sizeof "https://bind" - 1U;

    static const char *const paths[] = {"/bind", "/bind/qr", "/bind/qr/open"};
    for (size_t i = 0; i < sizeof paths / sizeof *paths; ++i) {
        const size_t len = strlen(paths[i]);
        if (n > 8U + len && !memcmp(base + n - len, paths[i], len)) return n - len;
    }
    return n;
}

static size_t binding_url(char dst[BIND_QR_MAX_BYTES + 1U], const char *base, const char *code)
{
    static const char suffix[] = "/bind/qr/open?code=";
    if (!code || strlen(code) != 6U || strspn(code, "0123456789") != 6U) return 0;
    if (!base || !*base) return 0;
    if (strncmp(base, "https://", 8) || !base[8] || base[8] == '/' || base[8] == ':') return 0;
    size_t n = strlen(base);
    while (n && base[n - 1] == '/') --n;
    n = binding_root_length(base, n);
    if (n > BIND_QR_MAX_BYTES - (sizeof suffix - 1U) - 6U || base[n - 1] == '/') return 0;
    for (size_t i = 8; i < n; ++i)
        if ((base[i] == '/' && base[i - 1] == '/') ||
            (unsigned char)base[i] <= ' ' || base[i] == 127 || strchr("@?#\\", base[i])) return 0;
    memcpy(dst, base, n);
    memcpy(dst + n, suffix, sizeof suffix - 1U);
    n += sizeof suffix - 1U;
    memcpy(dst + n, code, 6);
    dst[n + 6] = '\0';
    return n + 6;
}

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

static void binding_words(const char *url, unsigned length, uint8_t *words, unsigned data, unsigned ecc)
{
    /* Byte mode, eight-bit length, payload, four zero terminator bits. */
    words[0] = (uint8_t)(0x40U | (length >> 4));
    words[1] = (uint8_t)(length << 4);
    for (unsigned i = 0; i < length; ++i) {
        const uint8_t c = (uint8_t)url[i];
        words[i + 1] |= c >> 4;
        words[i + 2] = (uint8_t)(c << 4);
    }
    for (unsigned i = length + 2; i < data; ++i)
        words[i] = ((i - length) & 1U) ? 0x11 : 0xec;

    /* Reed-Solomon generator, roots 1, 2, 4, ... in GF(256). */
    uint8_t generator[26] = {0};
    generator[ecc - 1] = 1;
    uint8_t root = 1;
    for (unsigned i = 0; i < ecc; ++i) {
        for (unsigned j = 0; j < ecc; ++j) {
            generator[j] = qr_multiply(generator[j], root);
            if (j + 1 < ecc) generator[j] ^= generator[j + 1];
        }
        root = qr_multiply(root, 2);
    }
    uint8_t *parity = words + data;
    for (unsigned i = 0; i < data; ++i) {
        const uint8_t factor = words[i] ^ parity[0];
        memmove(parity, parity + 1, ecc - 1);
        parity[ecc - 1] = 0;
        for (unsigned j = 0; j < ecc; ++j) parity[j] ^= qr_multiply(factor, generator[j]);
    }
}

/* Return -1 for data modules. Reflect the three corner patterns onto
 * the top-left finder, with separate copies of the L/0 format string. */
static int binding_pattern(unsigned side, unsigned x, unsigned y)
{
    const unsigned format = 0x77c4U;
    const unsigned corner = side - 8, center = side - 7;
    if (x == 6 && y >= 8 && y < corner) return !(y & 1U);
    if (y == 6 && x >= 8 && x < corner) return !(x & 1U);
    if (x == 8 && y == corner) return 1;
    if (x == 8 && y <= 8) return (format >> (y < 6 ? y : y - 1)) & 1U;
    if (x == 8 && y > corner) return (format >> (y - corner + 7)) & 1U;
    if (y == 8 && x < 8) return (format >> (x < 6 ? 14 - x : 8)) & 1U;
    if (y == 8 && x >= corner) return (format >> (side - 1 - x)) & 1U;
    if (x >= center - 2 && x <= center + 2 && y >= center - 2 && y <= center + 2)
        return x == center - 2 || x == center + 2 || y == center - 2 || y == center + 2 ||
               (x == center && y == center);
    if (x >= corner && y < 8) x = side - 1 - x;
    if (y >= corner && x < 8) y = side - 1 - y;
    if (x >= 8 || y >= 8) return -1;
    if (x == 7 || y == 7) return 0;
    return !x || !y || x == 6 || y == 6 || (x >= 2 && x <= 4 && y >= 2 && y <= 4);
}

static void binding_qr(const char *url, unsigned length, binding_qr_t *qr)
{
    static const uint8_t data[] = {34, 55, 80, 108}, ecc[] = {10, 15, 20, 26};
    const unsigned index = length <= 32 ? 0 : length <= 53 ? 1 : length <= 78 ? 2 : 3;
    const unsigned side = 25 + 4 * index;
    qr->side = side;
    uint8_t words[108 + 26] = {0};
    binding_words(url, length, words, data[index], ecc[index]);
    const unsigned bits = (data[index] + ecc[index]) * 8U;
    unsigned bit = 0;
    /* Two columns per stripe, alternating upwards and downwards. */
    for (unsigned stripe = 0; stripe < side / 2; ++stripe) {
        const unsigned col = side - 1 - 2 * stripe;
        const unsigned right = col > 6 ? col : col - 1;
        for (unsigned i = 0; i < side; ++i) {
            const unsigned y = (stripe & 1U) ? i : side - 1 - i;
            for (unsigned j = 0; j < 2; ++j) {
                const unsigned x = right - j;
                int dark = binding_pattern(side, x, y);
                if (dark < 0) {
                    dark = bit < bits ? (words[bit / 8] >> (7 - bit % 8)) & 1U : 0;
                    dark ^= !((x + y) & 1U);
                    ++bit;
                }
                if (dark) qr->rows[y][x / 8] |= (uint8_t)(1U << (x % 8));
            }
        }
    }
    for (unsigned y = 0; y < side; ++y)
        if (binding_pattern(side, 6, y)) qr->rows[y][0] |= 1U << 6;
}
