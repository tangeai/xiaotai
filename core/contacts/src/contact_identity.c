// SPDX-License-Identifier: MIT
/* Stateless operations on a single borrowed book revision. */
#include "../../internal/contact_identity.h"
#include <string.h>

/* SipHash-2-4 for short local keys. The port's digest operations may block.
 * These readers need bounded work without I/O, heap or a per-row ID cache.
 * Byte order is local to this process, just like the opaque ID itself. */
static uint64_t rotate(uint64_t x, unsigned bits)
{
    return (x << bits) | (x >> (64 - bits));
}

static void sip_round(uint64_t v[4])
{
    v[0] += v[1];
    v[1] = rotate(v[1], 13) ^ v[0];
    v[0] = rotate(v[0], 32);
    v[2] += v[3];
    v[3] = rotate(v[3], 16) ^ v[2];
    v[0] += v[3];
    v[3] = rotate(v[3], 21) ^ v[0];
    v[2] += v[1];
    v[1] = rotate(v[1], 17) ^ v[2];
    v[2] = rotate(v[2], 32);
}

static uint64_t short_hash(const uint64_t key[2], const void *data, size_t len)
{
    uint64_t v[] = {key[0] ^ UINT64_C(0x736f6d6570736575), key[1] ^ UINT64_C(0x646f72616e646f6d),
                    key[0] ^ UINT64_C(0x6c7967656e657261), key[1] ^ UINT64_C(0x7465646279746573)};
    const uint8_t *bytes = data;
    for (size_t i = 0; i <= len; i += 8) {
        uint64_t word = 0;
        if (len - i >= 8) {
            memcpy(&word, bytes + i, 8);
        } else {
            word = (uint64_t)len << 56;
            for (size_t j = 0; j < len - i; ++j) word |= (uint64_t)bytes[i + j] << (8 * j);
        }
        v[3] ^= word;
        sip_round(v);
        sip_round(v);
        v[0] ^= word;
    }
    v[2] ^= 0xffU;
    for (unsigned i = 0; i < 4; ++i) sip_round(v);
    return v[0] ^ v[1] ^ v[2] ^ v[3];
}

static uint32_t channel_tag(const uint64_t format_key[2], const contact_id_t *id, uint8_t channel)
{
    /* Mask the channel bit with a tag over the binding and salted value.
     * Opposite channels always disagree, even after the row disappears. */
    const uint64_t hash = short_hash(format_key, id, offsetof(contact_id_t, tag));
    const uint32_t mask = (uint32_t)(hash >> 32) | 1U;
    return (uint32_t)hash ^ (channel == XIAOTAI_UI_CONTACT_WECHAT ? mask : 0U);
}

static uint64_t row_value(const uint64_t salt[2], const char *id, uint8_t channel)
{
    const uint64_t key[] = {salt[0], salt[1] ^ channel};
    return short_hash(key, id, strlen(id));
}

xiaotai_err_t contact_encode(contact_rows_t rows, uint16_t index, xiaotai_ui_contact_id_t *out)
{
    if (index >= rows.count) return XIAOTAI_ERR_INVALID_ARG;
    const char *key = rows.row(rows.channel, index);
    if (!key[0]) return XIAOTAI_ERR_INVALID_STATE;
    contact_id_t id = {.value = row_value(rows.salt, key, rows.channel), .epoch = rows.epoch};
    id.tag = channel_tag(rows.format_key, &id, rows.channel);
    memcpy(out->opaque, &id, sizeof id);
    return XIAOTAI_OK;
}

xiaotai_err_t contact_find(contact_rows_t rows, const contact_id_t *id, uint16_t *out)
{
    if (id->tag != channel_tag(rows.format_key, id, rows.channel)) return XIAOTAI_ERR_INVALID_ARG;
    if (id->epoch != rows.epoch) return XIAOTAI_ERR_INVALID_STATE;

    bool complete = rows.complete;
    uint16_t match = rows.count;
    for (uint16_t i = 0; i < rows.count; ++i) {
        const char *key = rows.row(rows.channel, i);
        if (!key[0]) complete = false;
        else if (row_value(rows.salt, key, rows.channel) == id->value) {
            if (match != rows.count) return XIAOTAI_ERR_INVALID_STATE;
            match = i;
        }
    }
    if (match == rows.count) return complete ? XIAOTAI_ERR_NOT_FOUND : XIAOTAI_ERR_INVALID_STATE;
    *out = match;
    return XIAOTAI_OK;
}

bool live_normalize_contact_name(const char *src, char *dst, size_t cap)
{
    if (!src || !dst || cap == 0U) return false;
    size_t used = 0U;
    for (; *src != '\0'; ++src) {
        unsigned char c = (unsigned char)*src;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f') continue;
        if (used + 1U >= cap) return false;
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32U);
        dst[used++] = (char)c;
    }
    dst[used] = '\0';
    return used > 0U;
}
