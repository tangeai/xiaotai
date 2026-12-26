// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* WPA/WPA2 Personal compatibility only. The supplicant and saved profiles
 * take a 32-byte PSK, never a plaintext passphrase. RFC 8018 5.2 with
 * HMAC-SHA1, the exact SSID bytes and 4096 iterations. Both HMAC pads
 * occupy one block, the input after either pad fits one final block.
 * No general-purpose digest API or optional system libraries. */
static void psk_clear(void *data, size_t size)
{
    volatile uint8_t *p = data;
    while (size--) *p++ = 0;
}

static uint32_t psk_rotl(uint32_t x, unsigned bits)
{
    return (x << bits) | (x >> (32 - bits));
}

static void psk_compress(uint32_t h[5], const uint8_t block[64])
{
    uint32_t words[16];
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (unsigned i = 0; i < 80; ++i) {
        unsigned j = i & 15u;
        if (i < 16) {
            const uint8_t *p = block + 4 * i;
            words[j] = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
        } else {
            words[j] = psk_rotl(words[(i - 3) & 15u] ^ words[(i - 8) & 15u] ^ words[(i - 14) & 15u] ^ words[j], 1);
        }
        uint32_t mix;
        if (i < 20)
            mix = ((b & c) | (~b & d)) + 0x5a827999u;
        else if (i < 40)
            mix = (b ^ c ^ d) + 0x6ed9eba1u;
        else if (i < 60)
            mix = ((b & c) | (b & d) | (c & d)) + 0x8f1bbcdcu;
        else
            mix = (b ^ c ^ d) + 0xca62c1d6u;
        uint32_t next = psk_rotl(a, 5) + mix + e + words[j];
        e = d;
        d = c;
        c = psk_rotl(b, 30);
        b = a;
        a = next;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    psk_clear(words, sizeof words);
}

static void psk_tail(const uint32_t prefix[5], const uint8_t *data, size_t n, uint8_t digest[20])
{
    uint32_t state[5];
    uint8_t block[64] = {0};
    memcpy(state, prefix, sizeof state);
    memcpy(block, data, n);
    block[n] = 0x80;
    const size_t bits = (64u + n) * 8u;
    block[62] = (uint8_t)(bits >> 8);
    block[63] = (uint8_t)bits;
    psk_compress(state, block);
    for (unsigned i = 0; i < 20; ++i) digest[i] = (uint8_t)(state[i / 4] >> (24u - 8u * (i % 4)));
    psk_clear(block, sizeof block);
    psk_clear(state, sizeof state);
}

static int station_psk(const char *passphrase, const char *ssid, uint8_t out[32])
{
    const size_t n = strlen(passphrase), salt = strlen(ssid);
    if (n < 8 || n > 63 || !salt || salt > 32) return -1;
    uint32_t inner[5] = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u, 0xc3d2e1f0u}, outer[5];
    memcpy(outer, inner, sizeof inner);
    uint8_t pad[64] = {0}, input[36] = {0}, u[20];
    memcpy(pad, passphrase, n);
    for (unsigned i = 0; i < 64; ++i) pad[i] ^= 0x36;
    psk_compress(inner, pad);
    for (unsigned i = 0; i < 64; ++i) pad[i] ^= 0x36 ^ 0x5c;
    psk_compress(outer, pad);
    psk_clear(pad, sizeof pad);
    memcpy(input, ssid, salt);
    memset(out, 0, 32);
    for (unsigned part = 0; part < 2; ++part) {
        input[salt + 3] = (uint8_t)(part + 1);
        size_t take = part ? 12u : 20u;
        for (unsigned round = 0; round < 4096; ++round) {
            psk_tail(inner, round ? u : input, round ? sizeof u : salt + 4, u);
            psk_tail(outer, u, sizeof u, u);
            for (size_t j = 0; j < take; ++j) out[20 * part + j] ^= u[j];
        }
    }
    psk_clear(inner, sizeof inner);
    psk_clear(outer, sizeof outer);
    psk_clear(u, sizeof u);
    return 0;
}
