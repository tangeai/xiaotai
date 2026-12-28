// SPDX-License-Identifier: MIT
/* Local detail selection. All state below is protected by the live lock. */
#include "live_state.h"
#include "xiaotai/port/sys.h"

#include <string.h>

/* The process key validates even expired IDs, so a damaged ID cannot be
 * mistaken for a deletion. Only the binding salt hashes private row IDs.
 * Keep the epoch allocator across live resets, never persist either key. */
static uint64_t format_key[2];
static uint32_t last_epoch;

typedef struct {
    uint64_t value;
    uint32_t epoch;
    uint32_t tag;
} contact_id_t;
_Static_assert(sizeof(contact_id_t) == sizeof(xiaotai_ui_contact_id_t), "local ID layout");

static bool has_salt(const live_contact_identity_t *identity)
{
    return identity->salt[0] || identity->salt[1];
}

uint32_t live_contact_binding_locked(const xiaotai_ui_binding_t *binding)
{
    const xiaotai_ui_binding_t *old = &live_snap_locked()->binding;
    live_contact_identity_t *identity = &g_live.contact_identity;
    if (old->state == binding->state && old->generation == binding->generation)
        return has_salt(identity) ? 0 : identity->epoch;
    if (old->state != XIAOTAI_UI_BOUND && binding->state != XIAOTAI_UI_BOUND) return 0;

    g_live.contacts_refresh = 0;
    xiaotai_live_wipe(identity, sizeof *identity);
    if (binding->state != XIAOTAI_UI_BOUND || last_epoch == UINT32_MAX) return 0;
    identity->epoch = ++last_epoch;
    return identity->epoch;
}

/* HMAC can block. Derive outside the live lock and commit at most once
 * for this epoch. A failed derivation leaves the optional readers closed.
 * This local context separates identifiers, it is not an authorization key. */
void live_contact_derive_salt(uint32_t epoch)
{
    uint64_t material[4] = {0};
    uint64_t context[] = {(uint64_t)xiaotai_time_us(), (uintptr_t)&g_live, (uintptr_t)material};
    const uint64_t input[] = {epoch, (uintptr_t)&format_key};
    const xiaotai_err_t err = xiaotai_hmac_sha256(context, sizeof context, input, sizeof input,
                                                  (uint8_t *)material);
    xiaotai_live_wipe(context, sizeof context);
    if (!err && (material[0] || material[1]) && (material[2] || material[3])) {
        live_lock_acquire();
        live_contact_identity_t *identity = &g_live.contact_identity;
        if (identity->epoch == epoch && !has_salt(identity)) {
            memcpy(identity->salt, material, sizeof identity->salt);
            if (!(format_key[0] || format_key[1])) memcpy(format_key, material + 2, sizeof format_key);
        }
        live_lock_release();
    }
    xiaotai_live_wipe(material, sizeof material);
}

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

static uint32_t channel_tag(const contact_id_t *id, uint8_t channel)
{
    /* Mask the channel bit with a tag over the binding and salted value.
     * Opposite channels always disagree, even after the row disappears. */
    const uint64_t hash = short_hash(format_key, id, offsetof(contact_id_t, tag));
    const uint32_t mask = (uint32_t)(hash >> 32) | 1U;
    return (uint32_t)hash ^ (channel == XIAOTAI_UI_CONTACT_WECHAT ? mask : 0U);
}

static uint64_t row_value(const char *id, uint8_t channel)
{
    const uint64_t *salt = g_live.contact_identity.salt;
    const uint64_t key[] = {salt[0], salt[1] ^ channel};
    return short_hash(key, id, strlen(id));
}

static const char *row_id(uint8_t channel, uint16_t index)
{
    return channel == XIAOTAI_UI_CONTACT_DEVICE ? g_live.devices[index].id : g_live.wechats[index].id;
}

static xiaotai_err_t lock_book(uint64_t generation, uint8_t channel, uint16_t *count)
{
    if (!generation || channel > XIAOTAI_UI_CONTACT_WECHAT) return XIAOTAI_ERR_INVALID_ARG;
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    const xiaotai_ui_snapshot_t *snap = live_snap_locked();
    if (!g_live.registered || g_live.ai.io_stopping || g_live.system_action == SYS_FACTORY_RESET ||
        g_live.sys_pending == SYS_FACTORY_RESET || snap->binding.state != XIAOTAI_UI_BOUND ||
        !has_salt(&g_live.contact_identity) || g_live.contact_identity.book == LIVE_BOOK_UNAVAILABLE ||
        snap->contacts_generation != generation) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    *count = channel == XIAOTAI_UI_CONTACT_DEVICE ? snap->device_count : snap->wechat_count;
    if (channel == XIAOTAI_UI_CONTACT_WECHAT && *count > g_live.wechat_entry_count)
        *count = g_live.wechat_entry_count;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_contact_id(uint64_t generation, uint8_t channel, uint16_t index,
                                   xiaotai_ui_contact_id_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    uint16_t count;
    xiaotai_err_t err = lock_book(generation, channel, &count);
    if (err) return err;
    if (index >= count) {
        err = XIAOTAI_ERR_INVALID_ARG;
    } else if (!row_id(channel, index)[0]) {
        err = XIAOTAI_ERR_INVALID_STATE;
    } else {
        contact_id_t id = {.value = row_value(row_id(channel, index), channel),
                           .epoch = g_live.contact_identity.epoch};
        id.tag = channel_tag(&id, channel);
        memcpy(out->opaque, &id, sizeof id);
    }
    live_lock_release();
    return err;
}

static xiaotai_err_t find_locked(uint8_t channel, uint16_t count, const contact_id_t *id, uint16_t *out)
{
    if (id->tag != channel_tag(id, channel)) return XIAOTAI_ERR_INVALID_ARG;
    if (id->epoch != g_live.contact_identity.epoch) return XIAOTAI_ERR_INVALID_STATE;

    bool complete = g_live.contact_identity.book == LIVE_BOOK_COMPLETE && !g_live.contacts_refresh;
    uint16_t match = count;
    for (uint16_t i = 0; i < count; ++i) {
        const char *key = row_id(channel, i);
        if (!key[0]) complete = false;
        else if (row_value(key, channel) == id->value) {
            if (match != count) return XIAOTAI_ERR_INVALID_STATE;
            match = i;
        }
    }
    if (match == count) return complete ? XIAOTAI_ERR_NOT_FOUND : XIAOTAI_ERR_INVALID_STATE;
    *out = match;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_find_contact(uint64_t generation, uint8_t channel,
                                     const xiaotai_ui_contact_id_t *id, uint16_t *out_index)
{
    if (!id || !out_index) return XIAOTAI_ERR_INVALID_ARG;
    contact_id_t local;
    memcpy(&local, id->opaque, sizeof local);
    if (!local.epoch) return XIAOTAI_ERR_INVALID_ARG;
    uint16_t count;
    xiaotai_err_t err = lock_book(generation, channel, &count);
    if (err) return err;
    err = find_locked(channel, count, &local, out_index);
    live_lock_release();
    return err;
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
