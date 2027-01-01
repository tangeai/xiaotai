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

static const char *row_id(uint8_t channel, uint16_t index)
{
    return channel == XIAOTAI_UI_CONTACT_DEVICE ? g_live.devices[index].id : g_live.wechats[index].id;
}

static xiaotai_err_t lock_book(uint64_t generation, uint8_t channel, contact_rows_t *rows)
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
    uint16_t count = channel == XIAOTAI_UI_CONTACT_DEVICE ? snap->device_count : snap->wechat_count;
    if (channel == XIAOTAI_UI_CONTACT_WECHAT && count > g_live.wechat_entry_count)
        count = g_live.wechat_entry_count;
    *rows = (contact_rows_t){
        .salt = g_live.contact_identity.salt, .format_key = format_key,
        .epoch = g_live.contact_identity.epoch, .channel = channel, .count = count, .row = row_id,
        .complete = g_live.contact_identity.book == LIVE_BOOK_COMPLETE && !g_live.contacts_refresh,
    };
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_contact_id(uint64_t generation, uint8_t channel, uint16_t index,
                                   xiaotai_ui_contact_id_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    contact_rows_t rows;
    xiaotai_err_t err = lock_book(generation, channel, &rows);
    if (err) return err;
    err = contact_encode(rows, index, out);
    live_lock_release();
    return err;
}

xiaotai_err_t xiaotai_ui_find_contact(uint64_t generation, uint8_t channel,
                                     const xiaotai_ui_contact_id_t *id, uint16_t *out_index)
{
    if (!id || !out_index) return XIAOTAI_ERR_INVALID_ARG;
    contact_id_t local;
    memcpy(&local, id->opaque, sizeof local);
    if (!local.epoch) return XIAOTAI_ERR_INVALID_ARG;
    contact_rows_t rows;
    xiaotai_err_t err = lock_book(generation, channel, &rows);
    if (err) return err;
    err = contact_find(rows, &local, out_index);
    live_lock_release();
    return err;
}
