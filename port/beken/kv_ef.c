// SPDX-License-Identifier: MIT
/* KV backend on Beken BK7258 EasyFlash (<easyflash.h>) under port/common/kv_worker.c.
 *
 * EasyFlash stores flat key->blob entries. To match the NVS contract of
 * kv_backend.h (namespaces, strict type separation between blob/string/each
 * integer width, and erase_all per namespace):
 *   - User entries use prefix "xtk:<space>:<key>" with a 4-byte header
 *     {'X', 'K', type_tag, 0} followed by raw payload bytes.
 *   - Per-namespace index uses a disjoint prefix "xti:<space>" so user keys
 *     named "__idx" (or any other valid key) can never collide with metadata.
 *   - Writes register new keys in the index BEFORE writing the payload (rolling
 *     back the index if the payload write fails) so erase_all never misses a
 *     written key; partial erase_all failures preserve remaining keys in index. */
#include "kv_backend.h"

#include <easyflash.h>
#include <stdio.h>
#include <string.h>
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#define BK_KV_SPACES_MAX 16U
#define BK_KV_KEYS_PER_SPACE_MAX 64U
#define BK_KV_EF_KEY_MAX (4U + XIAOTAI_KV_NAME_MAX + 1U + XIAOTAI_KV_NAME_MAX + 1U)
#define BK_KV_HDR_BYTES 4U
#define BK_KV_MAGIC0 'X'
#define BK_KV_MAGIC1 'K'

enum {
    BK_KV_TAG_BLOB = 0x10U,
    BK_KV_TAG_STR = 0x11U,
    BK_KV_TAG_INT_BASE = 0x20U,
};

typedef struct {
    bool open;
    char space[XIAOTAI_KV_NAME_MAX + 1U];
} bk_kv_slot_t;

typedef struct {
    uint32_t count;
    char keys[BK_KV_KEYS_PER_SPACE_MAX][XIAOTAI_KV_NAME_MAX + 1U];
} bk_kv_index_t;

static bk_kv_slot_t s_slots[BK_KV_SPACES_MAX];

static void format_ef_key(const char *space, const char *key, char out[BK_KV_EF_KEY_MAX])
{
    (void)snprintf(out, BK_KV_EF_KEY_MAX, "xtk:%s:%s", space, key);
}

static void format_idx_key(const char *space, char out[BK_KV_EF_KEY_MAX])
{
    (void)snprintf(out, BK_KV_EF_KEY_MAX, "xti:%s", space);
}

static bk_kv_slot_t *slot_from_handle(xiaotai_kv_handle_t handle)
{
    if (handle == 0U || handle > BK_KV_SPACES_MAX) return NULL;
    bk_kv_slot_t *slot = &s_slots[handle - 1U];
    return slot->open ? slot : NULL;
}

static bool load_index(const char *space, bk_kv_index_t *idx)
{
    memset(idx, 0, sizeof(*idx));
    char ikey[BK_KV_EF_KEY_MAX];
    format_idx_key(space, ikey);
    size_t saved = 0U;
    const size_t got = ef_get_env_blob(ikey, idx, sizeof(*idx), &saved);
    if (got == 0U || saved != got || got < sizeof(uint32_t)) return false;
    if (idx->count > BK_KV_KEYS_PER_SPACE_MAX) {
        idx->count = 0U;
        return false;
    }
    return true;
}

static xiaotai_err_t save_index(const char *space, const bk_kv_index_t *idx)
{
    char ikey[BK_KV_EF_KEY_MAX];
    format_idx_key(space, ikey);
    const size_t bytes = sizeof(uint32_t) + (size_t)idx->count * (XIAOTAI_KV_NAME_MAX + 1U);
    return ef_set_env_blob(ikey, idx, bytes) == EF_NO_ERR ? XIAOTAI_OK : XIAOTAI_FAIL;
}

static xiaotai_err_t index_add_key(const char *space, const char *key, bool *added_new)
{
    if (added_new) *added_new = false;
    bk_kv_index_t *idx = (bk_kv_index_t *)xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1U, sizeof(*idx));
    if (!idx) return XIAOTAI_ERR_NO_MEM;
    (void)load_index(space, idx);
    for (uint32_t i = 0U; i < idx->count; ++i) {
        if (strcmp(idx->keys[i], key) == 0) {
            xiaotai_mem_free(idx);
            return XIAOTAI_OK;
        }
    }
    if (idx->count >= BK_KV_KEYS_PER_SPACE_MAX) {
        xiaotai_mem_free(idx);
        return XIAOTAI_ERR_NO_MEM;
    }
    strncpy(idx->keys[idx->count], key, XIAOTAI_KV_NAME_MAX);
    idx->keys[idx->count][XIAOTAI_KV_NAME_MAX] = '\0';
    ++idx->count;
    const xiaotai_err_t err = save_index(space, idx);
    if (err == XIAOTAI_OK && added_new) *added_new = true;
    xiaotai_mem_free(idx);
    return err;
}

static void index_remove_key(const char *space, const char *key)
{
    bk_kv_index_t *idx = (bk_kv_index_t *)xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1U, sizeof(*idx));
    if (!idx) return;
    if (load_index(space, idx)) {
        for (uint32_t i = 0U; i < idx->count; ++i) {
            if (strcmp(idx->keys[i], key) == 0) {
                if (i + 1U < idx->count) {
                    memcpy(idx->keys[i], idx->keys[idx->count - 1U], XIAOTAI_KV_NAME_MAX + 1U);
                }
                --idx->count;
                (void)save_index(space, idx);
                break;
            }
        }
    }
    xiaotai_mem_free(idx);
}

bool xiaotai_kv_backend_recovery_error(xiaotai_err_t error)
{
    (void)error;
    return false;
}

xiaotai_err_t xiaotai_kv_backend_init(void)
{
    const xiaotai_err_t stack = xiaotai_require_internal_stack("easyflash_init");
    if (stack != XIAOTAI_OK) return stack;
    return easyflash_init() == EF_NO_ERR ? XIAOTAI_OK : XIAOTAI_FAIL;
}

xiaotai_err_t xiaotai_kv_backend_open(const char *space, bool write, xiaotai_kv_handle_t *handle)
{
    if (!space || !*space || !handle) return XIAOTAI_ERR_INVALID_ARG;
    if (write) {
        const xiaotai_err_t stack = xiaotai_require_internal_stack("ef_open_write");
        if (stack != XIAOTAI_OK) return stack;
    }

    char ikey[BK_KV_EF_KEY_MAX];
    format_idx_key(space, ikey);
    uint32_t probe = 0U;
    size_t saved = 0U;
    const size_t got = ef_get_env_blob(ikey, &probe, sizeof(probe), &saved);
    if (!write && (got == 0U || saved < sizeof(uint32_t))) {
        return XIAOTAI_ERR_NOT_FOUND;
    }

    size_t free_idx = BK_KV_SPACES_MAX;
    for (size_t i = 0U; i < BK_KV_SPACES_MAX; ++i) {
        if (!s_slots[i].open) {
            free_idx = i;
            break;
        }
    }
    if (free_idx == BK_KV_SPACES_MAX) return XIAOTAI_ERR_NO_MEM;

    if (write && (got == 0U || saved < sizeof(uint32_t))) {
        const uint32_t zero = 0U;
        if (ef_set_env_blob(ikey, &zero, sizeof(zero)) != EF_NO_ERR) return XIAOTAI_FAIL;
    }

    s_slots[free_idx].open = true;
    strncpy(s_slots[free_idx].space, space, XIAOTAI_KV_NAME_MAX);
    s_slots[free_idx].space[XIAOTAI_KV_NAME_MAX] = '\0';
    *handle = (xiaotai_kv_handle_t)(free_idx + 1U);
    return XIAOTAI_OK;
}

void xiaotai_kv_backend_close(xiaotai_kv_handle_t handle)
{
    bk_kv_slot_t *slot = slot_from_handle(handle);
    if (slot) slot->open = false;
}

static xiaotai_err_t read_tagged(xiaotai_kv_handle_t handle, const char *key, uint8_t want_tag,
                                 bool strict, void *data, size_t *size)
{
    bk_kv_slot_t *slot = slot_from_handle(handle);
    if (!slot || !key || !size) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t stack = xiaotai_require_internal_stack("ef_get");
    if (stack != XIAOTAI_OK) return stack;

    char ef_key[BK_KV_EF_KEY_MAX];
    format_ef_key(slot->space, key, ef_key);

    uint8_t hdr[BK_KV_HDR_BYTES] = {0};
    size_t saved = 0U;
    const size_t got_hdr = ef_get_env_blob(ef_key, hdr, sizeof(hdr), &saved);
    if (got_hdr < BK_KV_HDR_BYTES || saved < BK_KV_HDR_BYTES ||
        hdr[0] != BK_KV_MAGIC0 || hdr[1] != BK_KV_MAGIC1) {
        return XIAOTAI_ERR_NOT_FOUND;
    }
    if (hdr[2] != want_tag) {
        return strict ? XIAOTAI_ERR_INVALID_ARG : XIAOTAI_ERR_NOT_FOUND;
    }

    const size_t payload_len = saved - BK_KV_HDR_BYTES;
    if (!data) {
        *size = payload_len;
        return XIAOTAI_OK;
    }
    if (*size < payload_len) {
        *size = payload_len;
        return XIAOTAI_ERR_INVALID_SIZE;
    }

    uint8_t *tmp = (uint8_t *)xiaotai_mem_alloc(XIAOTAI_MEM_INTERNAL, saved);
    if (!tmp) return XIAOTAI_ERR_NO_MEM;
    size_t saved2 = 0U;
    const size_t got = ef_get_env_blob(ef_key, tmp, saved, &saved2);
    if (got != saved || saved2 != saved) {
        xiaotai_mem_free(tmp);
        return XIAOTAI_FAIL;
    }
    if (payload_len > 0U) memcpy(data, tmp + BK_KV_HDR_BYTES, payload_len);
    xiaotai_mem_free(tmp);
    *size = payload_len;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_kv_backend_get(xiaotai_kv_handle_t handle, const char *key, bool text,
                                     void *data, size_t *size)
{
    return read_tagged(handle, key, text ? BK_KV_TAG_STR : BK_KV_TAG_BLOB, false, data, size);
}

xiaotai_err_t xiaotai_kv_backend_get_blob_strict(xiaotai_kv_handle_t handle, const char *key,
                                                 void *data, size_t *size)
{
    return read_tagged(handle, key, BK_KV_TAG_BLOB, true, data, size);
}

xiaotai_err_t xiaotai_kv_backend_get_str_strict(xiaotai_kv_handle_t handle, const char *key,
                                                void *data, size_t *size)
{
    return read_tagged(handle, key, BK_KV_TAG_STR, true, data, size);
}

xiaotai_err_t xiaotai_kv_backend_get_int(xiaotai_kv_handle_t handle, const char *key,
                                         xiaotai_kv_int_t type, int64_t *value)
{
    if (!value) return XIAOTAI_ERR_INVALID_ARG;
    int64_t stored = 0;
    size_t sz = sizeof(stored);
    const xiaotai_err_t err = read_tagged(handle, key, (uint8_t)(BK_KV_TAG_INT_BASE + (uint8_t)type),
                                          false, &stored, &sz);
    if (err != XIAOTAI_OK) return err;
    if (sz != sizeof(stored)) return XIAOTAI_FAIL;
    *value = stored;
    return XIAOTAI_OK;
}

static xiaotai_err_t write_tagged(xiaotai_kv_handle_t handle, const char *key, uint8_t tag,
                                  const void *data, size_t size)
{
    bk_kv_slot_t *slot = slot_from_handle(handle);
    if (!slot || !key || (!data && size > 0U)) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t stack = xiaotai_require_internal_stack("ef_set");
    if (stack != XIAOTAI_OK) return stack;

    /* Register key in namespace index BEFORE writing the data blob so a failed
     * index update can never leave behind an unindexed key missed by erase_all. */
    bool added_new = false;
    const xiaotai_err_t ierr = index_add_key(slot->space, key, &added_new);
    if (ierr != XIAOTAI_OK) return ierr;

    const size_t total = BK_KV_HDR_BYTES + size;
    uint8_t *buf = (uint8_t *)xiaotai_mem_alloc(XIAOTAI_MEM_INTERNAL, total);
    if (!buf) {
        if (added_new) index_remove_key(slot->space, key);
        return XIAOTAI_ERR_NO_MEM;
    }
    buf[0] = BK_KV_MAGIC0;
    buf[1] = BK_KV_MAGIC1;
    buf[2] = tag;
    buf[3] = 0U;
    if (size > 0U) memcpy(buf + BK_KV_HDR_BYTES, data, size);

    char ef_key[BK_KV_EF_KEY_MAX];
    format_ef_key(slot->space, key, ef_key);
    const EfErrCode rc = ef_set_env_blob(ef_key, buf, total);
    xiaotai_mem_free(buf);
    if (rc != EF_NO_ERR) {
        if (added_new) index_remove_key(slot->space, key);
        return XIAOTAI_FAIL;
    }
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_kv_backend_set(xiaotai_kv_handle_t handle, const char *key, bool text,
                                     const void *data, size_t size)
{
    if (text && (!data || size == 0U || ((const char *)data)[size - 1U] != '\0')) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    return write_tagged(handle, key, text ? BK_KV_TAG_STR : BK_KV_TAG_BLOB, data, size);
}

xiaotai_err_t xiaotai_kv_backend_set_int(xiaotai_kv_handle_t handle, const char *key,
                                         xiaotai_kv_int_t type, int64_t value)
{
    return write_tagged(handle, key, (uint8_t)(BK_KV_TAG_INT_BASE + (uint8_t)type),
                        &value, sizeof(value));
}

xiaotai_err_t xiaotai_kv_backend_erase(xiaotai_kv_handle_t handle, const char *key)
{
    bk_kv_slot_t *slot = slot_from_handle(handle);
    if (!slot || !key) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t stack = xiaotai_require_internal_stack("ef_del");
    if (stack != XIAOTAI_OK) return stack;

    char ef_key[BK_KV_EF_KEY_MAX];
    format_ef_key(slot->space, key, ef_key);
    const EfErrCode rc = ef_del_env(ef_key);
    if (rc != EF_NO_ERR && rc != EF_ENV_NAME_ERR) return XIAOTAI_FAIL;
    index_remove_key(slot->space, key);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_kv_backend_erase_all(xiaotai_kv_handle_t handle)
{
    bk_kv_slot_t *slot = slot_from_handle(handle);
    if (!slot) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t stack = xiaotai_require_internal_stack("ef_del_all");
    if (stack != XIAOTAI_OK) return stack;

    bk_kv_index_t *idx = (bk_kv_index_t *)xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1U, sizeof(*idx));
    if (!idx) return XIAOTAI_ERR_NO_MEM;
    bk_kv_index_t *rem = (bk_kv_index_t *)xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1U, sizeof(*rem));
    if (!rem) {
        xiaotai_mem_free(idx);
        return XIAOTAI_ERR_NO_MEM;
    }

    xiaotai_err_t err = XIAOTAI_OK;
    if (load_index(slot->space, idx)) {
        for (uint32_t i = 0U; i < idx->count; ++i) {
            char ef_key[BK_KV_EF_KEY_MAX];
            format_ef_key(slot->space, idx->keys[i], ef_key);
            const EfErrCode rc = ef_del_env(ef_key);
            if (rc != EF_NO_ERR && rc != EF_ENV_NAME_ERR) {
                err = XIAOTAI_FAIL;
                if (rem->count < BK_KV_KEYS_PER_SPACE_MAX) {
                    memcpy(rem->keys[rem->count++], idx->keys[i], XIAOTAI_KV_NAME_MAX + 1U);
                }
            }
        }
        const xiaotai_err_t serr = save_index(slot->space, rem);
        if (err == XIAOTAI_OK) err = serr;
    }
    xiaotai_mem_free(rem);
    xiaotai_mem_free(idx);
    return err;
}

xiaotai_err_t xiaotai_kv_backend_commit(xiaotai_kv_handle_t handle)
{
    if (!slot_from_handle(handle)) return XIAOTAI_ERR_INVALID_ARG;
    return xiaotai_require_internal_stack("ef_commit");
}
