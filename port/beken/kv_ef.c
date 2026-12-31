// SPDX-License-Identifier: MIT
/* KV backend on Beken BK7258 EasyFlash (<easyflash.h>) under port/common/kv_worker.c.
 *
 * EasyFlash stores flat key->blob entries with EF_ENV_NAME_MAX == 32 (max 31
 * non-NUL characters per bk_avdk_smp 398cab28 ef_def.h:50).
 *
 * Collision-free, <= 31-byte bijective key encoding (XIAOTAI_KV_NAME_MAX == 15):
 *   - Data entries: byte 0 = 'A' + (strlen(space) - 1) ('A'..'O' for 1..15),
 *     followed by raw space bytes and raw key bytes (max 1 + 15 + 15 = 31 bytes).
 *     Because byte 0 encodes the exact namespace length, (space="a:b", key="c")
 *     ("Ca:bc") and (space="a", key="b:c") ("Aab:c") can never collide.
 *   - Per-namespace index: byte 0 = 'Z', followed by raw space bytes (max 16 bytes).
 *     Disjoint leading byte ('Z' vs 'A'..'O') prevents any user key (including
 *     "__idx") from colliding with namespace metadata.
 *   - Writes register new keys in the index BEFORE writing the payload (rolling
 *     back the index if the payload write fails) so erase_all never misses a
 *     written key; partial erase_all failures retain un-erased keys in index. */
#include "kv_backend.h"
#include "bk_internal.h"

#include <easyflash.h>
#include <stdatomic.h>
#include <string.h>
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#define BK_KV_SPACES_MAX 16U
#define BK_KV_KEYS_PER_SPACE_MAX 64U
#define BK_KV_EF_NAME_LIMIT 32U /* Matches real 398cab28 ef_def.h:50 EF_ENV_NAME_MAX */
#define BK_KV_EF_KEY_MAX BK_KV_EF_NAME_LIMIT
#define BK_KV_HDR_BYTES 4U
#define BK_KV_SMALL_BUF_BYTES 64U
#define BK_KV_MAGIC0 'X'
#define BK_KV_MAGIC1 'K'

_Static_assert(1U + XIAOTAI_KV_NAME_MAX + XIAOTAI_KV_NAME_MAX < BK_KV_EF_NAME_LIMIT,
               "Encoded EasyFlash data key must fit within EF_ENV_NAME_MAX (32 incl. NUL)");
_Static_assert(XIAOTAI_KV_NAME_MAX <= 15U,
               "Namespace length tag ('A'..'O') supports up to 15-byte namespaces");

enum {
    BK_KV_TAG_BLOB = 0x10U,
    BK_KV_TAG_STR = 0x11U,
    BK_KV_TAG_INT_BASE = 0x20U,
};

typedef struct {
    bool open, write;
    char space[XIAOTAI_KV_NAME_MAX + 1U];
} bk_kv_slot_t;

typedef struct {
    uint32_t count;
    char keys[BK_KV_KEYS_PER_SPACE_MAX][XIAOTAI_KV_NAME_MAX + 1U];
} bk_kv_index_t;

static bk_kv_slot_t s_slots[BK_KV_SPACES_MAX];

/* kv_worker owns all handles and serializes open(write) through close,
 * including index rollback, erases and commit. Publish its identity at init.
 * A single atomic word orders write admission against terminal stop. */
enum { KV_READY = 1U, KV_WRITING = 2U, KV_STOPPING = 4U };
static atomic_uint s_state XIAOTAI_BK_SPINLOCK_ATTR;
static xiaotai_task_t s_worker;

void xiaotai_bk_kv_quiesce(uint32_t timeout_ms)
{
    const unsigned state = atomic_fetch_or(&s_state, KV_STOPPING);
    if (!(state & KV_WRITING) || xiaotai_task_is_current(&s_worker)) return;

    const int64_t start = xiaotai_time_us();
    /* Bound the number of sleeps even if the platform clock stops advancing. */
    for (uint32_t left = timeout_ms; left && (atomic_load(&s_state) & KV_WRITING);) {
        const int64_t elapsed = (xiaotai_time_us() - start) / 1000;
        if (elapsed >= timeout_ms) break;
        if (elapsed > 0 && timeout_ms - (uint32_t)elapsed < left) left = timeout_ms - (uint32_t)elapsed;
        const uint32_t delay = left < 10U ? left : 10U;
        xiaotai_delay_ms(delay);
        left -= delay;
    }
}

static bool format_ef_key(const char *space, const char *key, char out[BK_KV_EF_KEY_MAX])
{
    if (!space || !key) return false;
    const size_t slen = strlen(space);
    const size_t klen = strlen(key);
    if (slen == 0U || slen > XIAOTAI_KV_NAME_MAX || klen == 0U || klen > XIAOTAI_KV_NAME_MAX) {
        return false;
    }
    if (1U + slen + klen >= BK_KV_EF_KEY_MAX) return false;
    out[0] = (char)('A' + (slen - 1U));
    memcpy(out + 1U, space, slen);
    memcpy(out + 1U + slen, key, klen);
    out[1U + slen + klen] = '\0';
    return true;
}

static bool format_idx_key(const char *space, char out[BK_KV_EF_KEY_MAX])
{
    if (!space) return false;
    const size_t slen = strlen(space);
    if (slen == 0U || slen > XIAOTAI_KV_NAME_MAX || 1U + slen >= BK_KV_EF_KEY_MAX) {
        return false;
    }
    out[0] = 'Z';
    memcpy(out + 1U, space, slen);
    out[1U + slen] = '\0';
    return true;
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
    if (!format_idx_key(space, ikey)) return false;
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
    if (!format_idx_key(space, ikey)) return XIAOTAI_ERR_INVALID_ARG;
    const size_t bytes = sizeof(uint32_t) + (size_t)idx->count * (XIAOTAI_KV_NAME_MAX + 1U);
    return ef_set_env_blob(ikey, idx, bytes) == EF_NO_ERR ? XIAOTAI_OK : XIAOTAI_FAIL;
}

static void *kv_alloc(size_t size, bool zero)
{
    /* Prefer external BULK RAM (PSRAM on BK7258, mapped non-cacheable on AP/CP
     * and copied into CP SRAM by flash_server before hardware flash access) so
     * KV index/payload staging never OOMs under tight AP internal SRAM. */
    void *ptr = zero ? xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1U, size)
                     : xiaotai_mem_alloc(XIAOTAI_MEM_BULK, size);
    if (!ptr) {
        ptr = zero ? xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1U, size)
                   : xiaotai_mem_alloc(XIAOTAI_MEM_INTERNAL, size);
    }
    return ptr;
}

static xiaotai_err_t index_add_key(const char *space, const char *key, bool *added_new)
{
    if (added_new) *added_new = false;
    bk_kv_index_t *idx = (bk_kv_index_t *)kv_alloc(sizeof(*idx), true);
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
    bk_kv_index_t *idx = (bk_kv_index_t *)kv_alloc(sizeof(*idx), true);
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
    if (atomic_load(&s_state) != 0U) return XIAOTAI_ERR_INVALID_STATE;
    if (easyflash_init() != EF_NO_ERR) return XIAOTAI_FAIL;
    const xiaotai_err_t borrowed = xiaotai_task_borrow_current(&s_worker);
    if (borrowed != XIAOTAI_OK) return borrowed;
    unsigned cold = 0;
    return atomic_compare_exchange_strong(&s_state, &cold, KV_READY) ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_STATE;
}

xiaotai_err_t xiaotai_kv_backend_open(const char *space, bool write, xiaotai_kv_handle_t *handle)
{
    if (!space || !*space || !handle) return XIAOTAI_ERR_INVALID_ARG;
    if (write && atomic_load(&s_state) != KV_READY) return XIAOTAI_ERR_INVALID_STATE;
    char ikey[BK_KV_EF_KEY_MAX];
    if (!format_idx_key(space, ikey)) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t stack = xiaotai_require_internal_stack(write ? "ef_open_write" : "ef_open_read");
    if (stack != XIAOTAI_OK) return stack;

    if (!write) {
        uint32_t probe = 0U;
        size_t saved = 0U;
        const size_t got = ef_get_env_blob(ikey, &probe, sizeof(probe), &saved);
        if (got == 0U || saved < sizeof(uint32_t)) {
            return XIAOTAI_ERR_NOT_FOUND;
        }
    }

    size_t free_idx = BK_KV_SPACES_MAX;
    for (size_t i = 0U; i < BK_KV_SPACES_MAX; ++i) {
        if (!s_slots[i].open) {
            free_idx = i;
            break;
        }
    }
    if (free_idx == BK_KV_SPACES_MAX) return XIAOTAI_ERR_NO_MEM;

    unsigned ready = KV_READY;
    if (write && !atomic_compare_exchange_strong(&s_state, &ready, KV_READY | KV_WRITING))
        return XIAOTAI_ERR_INVALID_STATE;
    s_slots[free_idx].write = write;
    s_slots[free_idx].open = true;
    strncpy(s_slots[free_idx].space, space, XIAOTAI_KV_NAME_MAX);
    s_slots[free_idx].space[XIAOTAI_KV_NAME_MAX] = '\0';
    *handle = (xiaotai_kv_handle_t)(free_idx + 1U);
    return XIAOTAI_OK;
}

void xiaotai_kv_backend_close(xiaotai_kv_handle_t handle)
{
    bk_kv_slot_t *slot = slot_from_handle(handle);
    if (!slot) return;
    slot->open = false;
    if (slot->write) atomic_fetch_and(&s_state, ~KV_WRITING);
}

static xiaotai_err_t read_tagged(xiaotai_kv_handle_t handle, const char *key, uint8_t want_tag,
                                 bool strict, void *data, size_t *size)
{
    bk_kv_slot_t *slot = slot_from_handle(handle);
    if (!slot || !key || !size) return XIAOTAI_ERR_INVALID_ARG;
    char ef_key[BK_KV_EF_KEY_MAX];
    if (!format_ef_key(slot->space, key, ef_key)) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t stack = xiaotai_require_internal_stack("ef_get");
    if (stack != XIAOTAI_OK) return stack;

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

    uint8_t small[BK_KV_SMALL_BUF_BYTES];
    uint8_t *tmp = saved <= sizeof(small) ? small : (uint8_t *)kv_alloc(saved, false);
    if (!tmp) return XIAOTAI_ERR_NO_MEM;
    size_t saved2 = 0U;
    const size_t got = ef_get_env_blob(ef_key, tmp, saved, &saved2);
    if (got != saved || saved2 != saved) {
        if (tmp != small) xiaotai_mem_free(tmp);
        return XIAOTAI_FAIL;
    }
    if (payload_len > 0U) memcpy(data, tmp + BK_KV_HDR_BYTES, payload_len);
    if (tmp != small) xiaotai_mem_free(tmp);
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
    if (!slot->write) return XIAOTAI_ERR_INVALID_STATE;
    char ef_key[BK_KV_EF_KEY_MAX];
    if (!format_ef_key(slot->space, key, ef_key)) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t stack = xiaotai_require_internal_stack("ef_set");
    if (stack != XIAOTAI_OK) return stack;

    if (size > XIAOTAI_KV_VALUE_MAX) return XIAOTAI_ERR_INVALID_SIZE;
    const size_t total = BK_KV_HDR_BYTES + size;
    const uint8_t header[BK_KV_HDR_BYTES] = {BK_KV_MAGIC0, BK_KV_MAGIC1, tag, 0U};
    _Alignas(uint32_t) uint8_t small[BK_KV_SMALL_BUF_BYTES];
    /* KV worker serializes this probe with writes. EasyFlash returns the copied
     * length separately from the stored length. Never trust a prefix match. */
    if (size && !(tag == BK_KV_TAG_STR && size == 1U) && total <= sizeof(small)) {
        /* 398cab28 get_env ignores ef_port_read's result. Make any byte
         * left untouched by the device differ from the proposed encoding. */
        for (size_t i = 0; i < total; ++i) {
            const uint8_t byte = i < sizeof(header) ? header[i] : ((const uint8_t *)data)[i - sizeof(header)];
            small[i] = (uint8_t)~byte;
        }
        size_t saved = 0U;
        const size_t got = ef_get_env_blob(ef_key, small, total, &saved);
        if (got == total && saved == total && memcmp(small, header, sizeof(header)) == 0 &&
            memcmp(small + BK_KV_HDR_BYTES, data, size) == 0) {
            return XIAOTAI_OK;
        }
    }

    /* Register key in namespace index BEFORE writing the data blob so a failed
     * index update can never leave behind an unindexed key missed by erase_all. */
    bool added_new = false;
    const xiaotai_err_t ierr = index_add_key(slot->space, key, &added_new);
    if (ierr != XIAOTAI_OK) return ierr;

    uint8_t *buf = total <= sizeof(small) ? small : (uint8_t *)kv_alloc(total, false);
    if (!buf) {
        if (added_new) index_remove_key(slot->space, key);
        return XIAOTAI_ERR_NO_MEM;
    }
    memcpy(buf, header, sizeof(header));
    if (size > 0U) memcpy(buf + BK_KV_HDR_BYTES, data, size);

    const EfErrCode rc = ef_set_env_blob(ef_key, buf, total);
    if (buf != small) xiaotai_mem_free(buf);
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
    if (!slot->write) return XIAOTAI_ERR_INVALID_STATE;
    char ef_key[BK_KV_EF_KEY_MAX];
    if (!format_ef_key(slot->space, key, ef_key)) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t stack = xiaotai_require_internal_stack("ef_del");
    if (stack != XIAOTAI_OK) return stack;

    const EfErrCode rc = ef_del_env(ef_key);
    if (rc != EF_NO_ERR && rc != EF_ENV_NAME_ERR) return XIAOTAI_FAIL;
    index_remove_key(slot->space, key);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_kv_backend_erase_all(xiaotai_kv_handle_t handle)
{
    bk_kv_slot_t *slot = slot_from_handle(handle);
    if (!slot) return XIAOTAI_ERR_INVALID_ARG;
    if (!slot->write) return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_err_t stack = xiaotai_require_internal_stack("ef_del_all");
    if (stack != XIAOTAI_OK) return stack;

    bk_kv_index_t *idx = (bk_kv_index_t *)kv_alloc(sizeof(*idx), true);
    if (!idx) return XIAOTAI_ERR_NO_MEM;
    bk_kv_index_t *rem = (bk_kv_index_t *)kv_alloc(sizeof(*rem), true);
    if (!rem) {
        xiaotai_mem_free(idx);
        return XIAOTAI_ERR_NO_MEM;
    }

    xiaotai_err_t err = XIAOTAI_OK;
    if (load_index(slot->space, idx)) {
        for (uint32_t i = 0U; i < idx->count; ++i) {
            char ef_key[BK_KV_EF_KEY_MAX];
            if (!format_ef_key(slot->space, idx->keys[i], ef_key)) continue;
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
    bk_kv_slot_t *slot = slot_from_handle(handle);
    if (!slot) return XIAOTAI_ERR_INVALID_ARG;
    if (!slot->write) return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_err_t stack = xiaotai_require_internal_stack("ef_commit");
    if (stack != XIAOTAI_OK) return stack;
    /* No-op returning EF_NO_ERR in EasyFlash 4.x NG mode; commits in legacy mode. */
    return ef_save_env() == EF_NO_ERR ? XIAOTAI_OK : XIAOTAI_FAIL;
}
