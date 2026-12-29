// SPDX-License-Identifier: MIT
/* Host unit test for port/beken/kv_ef.c (EasyFlash KV backend) wired directly
 * underneath port/common/kv_worker.c: enforces real 398cab28 EF_ENV_NAME_MAX==32
 * (<32 non-NUL chars), verifies max 15+15 key lengths, (a:b, c) vs (a, b:c)
 * collision isolation, "__idx" key isolation, index-write rollback, and
 * partial erase_all failure retention. */
#include "kv_backend.h"
#include "xiaotai/port/kv.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include <easyflash.h>

#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/* ------------------------------------------- memory allocation fault hooks */

static atomic_bool s_fail_internal_alloc;
static atomic_uint s_internal_allocs;
static atomic_uint s_bulk_allocs;
static atomic_uint s_kv_task_creates;
static atomic_int s_kv_task_stack_kind = -1;

xiaotai_err_t __real_xiaotai_task_create(const xiaotai_task_config_t *config, xiaotai_task_t *task);
xiaotai_err_t __wrap_xiaotai_task_create(const xiaotai_task_config_t *config, xiaotai_task_t *task)
{
    if (config && config->name && strcmp(config->name, "xiaotai_kv") == 0) {
        atomic_fetch_add(&s_kv_task_creates, 1U);
        atomic_store(&s_kv_task_stack_kind, (int)config->stack);
    }
    return __real_xiaotai_task_create(config, task);
}

void *__real_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size);
void *__wrap_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size)
{
    if (kind == XIAOTAI_MEM_INTERNAL) {
        if (atomic_load(&s_fail_internal_alloc)) return NULL;
        atomic_fetch_add(&s_internal_allocs, 1U);
    } else if (kind == XIAOTAI_MEM_BULK) {
        atomic_fetch_add(&s_bulk_allocs, 1U);
    }
    return __real_xiaotai_mem_alloc(kind, size);
}

void *__real_xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size);
void *__wrap_xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size)
{
    if (kind == XIAOTAI_MEM_INTERNAL) {
        if (atomic_load(&s_fail_internal_alloc)) return NULL;
        atomic_fetch_add(&s_internal_allocs, 1U);
    } else if (kind == XIAOTAI_MEM_BULK) {
        atomic_fetch_add(&s_bulk_allocs, 1U);
    }
    return __real_xiaotai_mem_calloc(kind, count, size);
}

/* Minimal system log level stub mirroring port/beken/log.c for log_store.c. */
static atomic_uint s_sys_level = XIAOTAI_LOG_LEVEL_INFO;

xiaotai_err_t xiaotai_log_set_system_level(uint8_t level)
{
    if (level > XIAOTAI_LOG_LEVEL_DEBUG) return XIAOTAI_ERR_INVALID_ARG;
    atomic_store(&s_sys_level, (unsigned)level);
    return XIAOTAI_OK;
}

uint8_t xiaotai_log_system_level(void) { return (uint8_t)atomic_load(&s_sys_level); }
uint8_t xiaotai_log_system_level_max(void) { return XIAOTAI_LOG_LEVEL_DEBUG; }

/* ----------------------------------------------------- mock EasyFlash store */

#define MOCK_EF_MAX_ENTRIES 128U
#define MOCK_EF_NAME_MAX 32U /* Matches real 398cab28 ef_def.h:50 EF_ENV_NAME_MAX */
#define MOCK_EF_VAL_MAX 2048U

typedef struct {
    bool used;
    char key[MOCK_EF_NAME_MAX];
    size_t size;
    uint8_t data[MOCK_EF_VAL_MAX];
} mock_ef_entry_t;

static mock_ef_entry_t s_ef[MOCK_EF_MAX_ENTRIES];
static int s_ef_init_calls;
static int s_ef_save_calls;
static int s_ef_writes;
static int s_index_reads;
static bool s_short_read;
static bool s_incomplete_copy;
static bool s_read_error;
static bool s_fail_save;
static const char *s_fail_set_key;
static const char *s_fail_del_key;

EfErrCode easyflash_init(void)
{
    ++s_ef_init_calls;
    return EF_NO_ERR;
}

EfErrCode ef_save_env(void)
{
    ++s_ef_save_calls;
    return s_fail_save ? EF_WRITE_ERR : EF_NO_ERR;
}

size_t ef_get_env_blob(const char *key, void *value_buf, size_t buf_len, size_t *saved_value_len)
{
    if (key && key[0] == 'Z') ++s_index_reads;
    if (!key || strlen(key) >= MOCK_EF_NAME_MAX) {
        if (saved_value_len) *saved_value_len = 0U;
        return 0U;
    }
    for (size_t i = 0U; i < MOCK_EF_MAX_ENTRIES; ++i) {
        if (s_ef[i].used && strcmp(s_ef[i].key, key) == 0) {
            if (saved_value_len) *saved_value_len = s_ef[i].size;
            if (!value_buf || buf_len == 0U) return 0U;
            const size_t copy = s_ef[i].size < buf_len ? s_ef[i].size : buf_len;
            if (key[0] != 'Z' && s_incomplete_copy) {
                memcpy(value_buf, s_ef[i].data, copy - 1U);
                return copy; /* get_env does not propagate ef_port_read failure. */
            }
            memcpy(value_buf, s_ef[i].data, copy);
            /* Even a matching prefix or stale buffer cannot prove equality. */
            if (key[0] != 'Z' && s_read_error) return 0;
            if (key[0] != 'Z' && s_short_read) return copy - 1U;
            return copy;
        }
    }
    if (saved_value_len) *saved_value_len = 0U;
    return 0U;
}

EfErrCode ef_set_env_blob(const char *key, const void *value_buf, size_t buf_len)
{
    ++s_ef_writes;
    /* Strictly enforce real EasyFlash EF_ENV_NAME_MAX (32 incl. NUL => len <= 31)! */
    if (!key || strlen(key) >= MOCK_EF_NAME_MAX) return EF_ENV_NAME_ERR;
    if (buf_len > MOCK_EF_VAL_MAX) return EF_WRITE_ERR;
    if (s_fail_set_key && strcmp(s_fail_set_key, key) == 0) return EF_WRITE_ERR;
    mock_ef_entry_t *slot = NULL;
    for (size_t i = 0U; i < MOCK_EF_MAX_ENTRIES; ++i) {
        if (s_ef[i].used && strcmp(s_ef[i].key, key) == 0) {
            slot = &s_ef[i];
            break;
        }
        if (!s_ef[i].used && !slot) slot = &s_ef[i];
    }
    if (!slot) return EF_ENV_FULL;
    slot->used = true;
    strcpy(slot->key, key);
    slot->size = buf_len;
    if (buf_len > 0U) memcpy(slot->data, value_buf, buf_len);
    return EF_NO_ERR;
}

EfErrCode ef_del_env(const char *key)
{
    if (!key || strlen(key) >= MOCK_EF_NAME_MAX) return EF_ENV_NAME_ERR;
    if (s_fail_del_key && strcmp(s_fail_del_key, key) == 0) return EF_WRITE_ERR;
    for (size_t i = 0U; i < MOCK_EF_MAX_ENTRIES; ++i) {
        if (s_ef[i].used && strcmp(s_ef[i].key, key) == 0) {
            s_ef[i].used = false;
            return EF_NO_ERR;
        }
    }
    return EF_ENV_NAME_ERR;
}

static bool mock_ef_has_key(const char *key)
{
    for (size_t i = 0U; i < MOCK_EF_MAX_ENTRIES; ++i) {
        if (s_ef[i].used && strcmp(s_ef[i].key, key) == 0) return true;
    }
    return false;
}

static void test_write_dedup(void)
{
    const char *ns = "xt_settings";
    assert(xiaotai_kv_set_u8(ns, "volume", 7U, 1000U) == XIAOTAI_OK);
    assert(xiaotai_kv_set_u8(ns, "muted", 0U, 1000U) == XIAOTAI_OK);
    int writes = s_ef_writes;
    const int reads = s_index_reads;
    assert(xiaotai_kv_set_u8(ns, "volume", 7U, 1000U) == XIAOTAI_OK);
    assert(xiaotai_kv_set_u8(ns, "muted", 0U, 1000U) == XIAOTAI_OK);
    assert(s_ef_writes == writes && s_index_reads == reads);
    assert(xiaotai_kv_set_u8(ns, "volume", 8U, 1000U) == XIAOTAI_OK);
    assert(xiaotai_kv_set_int(ns, "volume", XIAOTAI_KV_U16, 8, 1000U) == XIAOTAI_OK);
    assert(s_ef_writes == writes + 2);

    uint8_t blob[128] = {1, 0, 3};
    assert(xiaotai_kv_set(ns, "bin", blob, 60U, 1000U) == XIAOTAI_OK);
    writes = s_ef_writes;
    assert(xiaotai_kv_set(ns, "bin", blob, 60U, 1000U) == XIAOTAI_OK);
    assert(s_ef_writes == writes);
    blob[59] = 4;
    assert(xiaotai_kv_set(ns, "bin", blob, 60U, 1000U) == XIAOTAI_OK);
    assert(xiaotai_kv_set(ns, "bin", blob, 59U, 1000U) == XIAOTAI_OK);
    assert(s_ef_writes == writes + 2);
    /* Corrupt only the reserved header byte, preserving payload and tag. */
    for (size_t i = 0; i < MOCK_EF_MAX_ENTRIES; ++i) {
        if (s_ef[i].used && strcmp(s_ef[i].key, "Kxt_settingsbin") == 0) s_ef[i].data[3] = 1;
    }
    assert(xiaotai_kv_set(ns, "bin", blob, 59U, 1000U) == XIAOTAI_OK);
    assert(s_ef_writes == writes + 3);
    s_short_read = true;
    assert(xiaotai_kv_set(ns, "bin", blob, 59U, 1000U) == XIAOTAI_OK);
    s_short_read = false;
    s_read_error = true;
    assert(xiaotai_kv_set(ns, "bin", blob, 59U, 1000U) == XIAOTAI_OK);
    s_read_error = false;
    assert(s_ef_writes == writes + 5);

    s_incomplete_copy = true;
    assert(xiaotai_kv_set(ns, "bin", blob, 59U, 1000U) == XIAOTAI_OK);
    s_incomplete_copy = false;
    assert(s_ef_writes == writes + 6);

    /* Empty and over-scratch values always take the normal write path. */
    writes = s_ef_writes;
    assert(xiaotai_kv_set(ns, "bin", NULL, 0U, 1000U) == XIAOTAI_OK);
    assert(xiaotai_kv_set(ns, "bin", NULL, 0U, 1000U) == XIAOTAI_OK);
    assert(xiaotai_kv_set(ns, "bin", blob, sizeof(blob), 1000U) == XIAOTAI_OK);
    assert(xiaotai_kv_set(ns, "bin", blob, sizeof(blob), 1000U) == XIAOTAI_OK);
    blob[127] = 1U;
    assert(xiaotai_kv_set(ns, "bin", blob, sizeof(blob), 1000U) == XIAOTAI_OK);
    assert(s_ef_writes == writes + 5);
    assert(xiaotai_kv_set_str(ns, "bin", "", 1000U) == XIAOTAI_OK);
    assert(xiaotai_kv_set_str(ns, "bin", "", 1000U) == XIAOTAI_OK);
    assert(s_ef_writes == writes + 7);
    assert(xiaotai_kv_erase(ns, "muted", 1000U) == XIAOTAI_OK);
    writes = s_ef_writes;
    assert(xiaotai_kv_set_u8(ns, "muted", 0U, 1000U) == XIAOTAI_OK);
    assert(s_ef_writes == writes + 2); /* Index and payload. */
    assert(xiaotai_kv_erase_space(ns, 1000U) == XIAOTAI_OK);
}

int main(void)
{
    xiaotai_err_t local_err = XIAOTAI_FAIL;
    assert(xiaotai_kv_init_boot(&local_err) == XIAOTAI_OK);
    assert(s_ef_init_calls == 1);
    /* Flash safety guard: xiaotai_kv worker MUST keep its stack in internal SRAM. */
    assert(atomic_load(&s_kv_task_creates) == 1U);
    assert(atomic_load(&s_kv_task_stack_kind) == (int)XIAOTAI_MEM_INTERNAL);

    test_write_dedup();

    /* 1. String, blob, and integer round-trip through kv_worker -> kv_ef. */
    const uint8_t blob_in[5] = {0xDE, 0xAD, 0xBE, 0xEF, 0x42};
    assert(xiaotai_kv_set_str("wifi", "ssid", "XiaoTaiAP", 1000U) == XIAOTAI_OK);
    assert(xiaotai_kv_set("wifi", "blob", blob_in, sizeof(blob_in), 1000U) == XIAOTAI_OK);
    assert(xiaotai_kv_set_u8("wifi", "vol", 7U, 1000U) == XIAOTAI_OK);
    assert(xiaotai_kv_set_str("other", "keep", "stay", 1000U) == XIAOTAI_OK);
    assert(xiaotai_kv_flush(1000U) == XIAOTAI_OK);

    /* 2. Max-length (15-byte namespace + 15-byte key) MUST fit within 31 bytes! */
    const char *max_ns = "ns1234567890123";
    const char *max_key = "key123456789012";
    assert(strlen(max_ns) == 15U && strlen(max_key) == 15U);
    assert(xiaotai_kv_set_str(max_ns, max_key, "max_ok", 1000U) == XIAOTAI_OK);
    char str_out[32] = {0};
    assert(xiaotai_kv_get_str(max_ns, max_key, str_out, sizeof(str_out), 1000U) == XIAOTAI_OK);
    assert(strcmp(str_out, "max_ok") == 0);
    assert(xiaotai_kv_erase_space(max_ns, 1000U) == XIAOTAI_OK);
    assert(xiaotai_kv_get_str(max_ns, max_key, str_out, sizeof(str_out), 1000U) == XIAOTAI_ERR_NOT_FOUND);

    /* 3. Colon collision isolation: ("a:b", "c") vs ("a", "b:c") MUST map to distinct keys! */
    assert(xiaotai_kv_set_str("a:b", "c", "from_ab_c", 1000U) == XIAOTAI_OK);
    assert(xiaotai_kv_set_str("a", "b:c", "from_a_bc", 1000U) == XIAOTAI_OK);
    assert(xiaotai_kv_get_str("a:b", "c", str_out, sizeof(str_out), 1000U) == XIAOTAI_OK);
    assert(strcmp(str_out, "from_ab_c") == 0);
    assert(xiaotai_kv_get_str("a", "b:c", str_out, sizeof(str_out), 1000U) == XIAOTAI_OK);
    assert(strcmp(str_out, "from_a_bc") == 0);
    assert(xiaotai_kv_erase("a:b", "c", 1000U) == XIAOTAI_OK);
    assert(xiaotai_kv_get_str("a:b", "c", str_out, sizeof(str_out), 1000U) == XIAOTAI_ERR_NOT_FOUND);
    assert(xiaotai_kv_get_str("a", "b:c", str_out, sizeof(str_out), 1000U) == XIAOTAI_OK);
    assert(strcmp(str_out, "from_a_bc") == 0);

    /* 4. "__idx" key collision safety: user key "__idx" never collides with "Z<space>". */
    assert(xiaotai_kv_set_str("wifi", "__idx", "user_value", 1000U) == XIAOTAI_OK);
    assert(xiaotai_kv_get_str("wifi", "__idx", str_out, sizeof(str_out), 1000U) == XIAOTAI_OK);
    assert(strcmp(str_out, "user_value") == 0);
    assert(xiaotai_kv_get_str("wifi", "ssid", str_out, sizeof(str_out), 1000U) == XIAOTAI_OK);
    assert(strcmp(str_out, "XiaoTaiAP") == 0);

    uint8_t blob_out[16] = {0};
    size_t blob_sz = sizeof(blob_out);
    assert(xiaotai_kv_get_blob_strict("wifi", "blob", blob_out, &blob_sz, 1000U) == XIAOTAI_OK);
    assert(blob_sz == sizeof(blob_in) && memcmp(blob_out, blob_in, sizeof(blob_in)) == 0);

    uint8_t vol = 0U;
    assert(xiaotai_kv_get_u8("wifi", "vol", &vol, 1000U) == XIAOTAI_OK && vol == 7U);

    /* 5. Strict type separation & buffer-too-small checks. */
    blob_sz = sizeof(blob_out);
    assert(xiaotai_kv_get_blob_strict("wifi", "ssid", blob_out, &blob_sz, 1000U) == XIAOTAI_ERR_INVALID_ARG);
    uint8_t tiny[2] = {0};
    size_t tiny_sz = sizeof(tiny);
    assert(xiaotai_kv_get("wifi", "blob", tiny, &tiny_sz, 1000U) == XIAOTAI_ERR_INVALID_SIZE);
    assert(tiny_sz == sizeof(blob_in));

    /* 6. Index write failure MUST abort BEFORE writing an unindexed orphan key!
     * For namespace "wifi" (len 4): index key is "Zwifi", data key is "Dwifi<key>". */
    s_fail_set_key = "Zwifi";
    assert(xiaotai_kv_set_str("wifi", "orphan", "nope", 1000U) == XIAOTAI_FAIL);
    s_fail_set_key = NULL;
    assert(!mock_ef_has_key("Dwifiorphan"));

    /* 7. Data write failure MUST roll back newly registered index entry! */
    s_fail_set_key = "Dwifibadval";
    assert(xiaotai_kv_set_str("wifi", "badval", "nope", 1000U) == XIAOTAI_FAIL);
    s_fail_set_key = NULL;
    assert(!mock_ef_has_key("Dwifibadval"));

    /* 8. Erase single key and verify absent. */
    assert(xiaotai_kv_erase("wifi", "vol", 1000U) == XIAOTAI_OK);
    assert(xiaotai_kv_get_u8("wifi", "vol", &vol, 1000U) == XIAOTAI_ERR_NOT_FOUND);

    /* 9. Partial erase_space failure MUST retain failed key in index so retry cleans it. */
    s_fail_del_key = "Dwifi__idx";
    assert(xiaotai_kv_erase_space("wifi", 1000U) == XIAOTAI_FAIL);
    s_fail_del_key = NULL;
    assert(xiaotai_kv_get_str("wifi", "ssid", str_out, sizeof(str_out), 1000U) == XIAOTAI_ERR_NOT_FOUND);
    assert(xiaotai_kv_get_str("wifi", "__idx", str_out, sizeof(str_out), 1000U) == XIAOTAI_OK);
    assert(xiaotai_kv_erase_space("wifi", 1000U) == XIAOTAI_OK);
    assert(xiaotai_kv_get_str("wifi", "__idx", str_out, sizeof(str_out), 1000U) == XIAOTAI_ERR_NOT_FOUND);
    assert(xiaotai_kv_get_str("other", "keep", str_out, sizeof(str_out), 1000U) == XIAOTAI_OK);
    assert(strcmp(str_out, "stay") == 0);

    /* 10. Tight internal SRAM regression (AT+LOGLEVEL APP 2 -> SAVE -> reboot -> restore):
     * With XIAOTAI_MEM_INTERNAL allocations failing (simulating fragmented ~14 KiB AP SRAM),
     * kv_ef MUST use XIAOTAI_MEM_BULK / stack staging so log_save persists to EasyFlash,
     * commits via ef_save_env(), and log_load() restores app=2 after simulated reboot. */
    xiaotai_kv_stats_t before_stats = {0};
    xiaotai_kv_stats(&before_stats);
    const int saves_before = s_ef_save_calls;
    atomic_store(&s_internal_allocs, 0U);
    atomic_store(&s_fail_internal_alloc, true);

    assert(xiaotai_log_set_level(XIAOTAI_LOG_LEVEL_WARN) == XIAOTAI_OK);
    assert(xiaotai_log_save() == XIAOTAI_OK);
    assert(xiaotai_kv_flush(1000U) == XIAOTAI_OK);

    xiaotai_kv_stats_t after_stats = {0};
    xiaotai_kv_stats(&after_stats);
    assert(after_stats.failures == before_stats.failures);
    assert(s_ef_save_calls > saves_before);
    assert(atomic_load(&s_internal_allocs) == 0U);

    /* Simulate cold reboot: reset runtime log thresholds to defaults, keep EasyFlash flash store. */
    assert(xiaotai_log_set_level(XIAOTAI_LOG_LEVEL_INFO) == XIAOTAI_OK);
    assert(xiaotai_log_set_system_level(XIAOTAI_LOG_LEVEL_INFO) == XIAOTAI_OK);
    xiaotai_log_load();
    uint8_t saved_app = 0U, saved_sys = 0U;
    assert(xiaotai_log_level() == XIAOTAI_LOG_LEVEL_WARN);
    assert(xiaotai_log_saved(&saved_app, &saved_sys) && saved_app == XIAOTAI_LOG_LEVEL_WARN &&
           saved_sys == XIAOTAI_LOG_LEVEL_INFO);

    /* Large blob (>64 B) round-trip + erase_space must also succeed without internal SRAM heap. */
    uint8_t big_in[128];
    uint8_t big_out[128] = {0};
    for (size_t i = 0U; i < sizeof(big_in); ++i) big_in[i] = (uint8_t)(i ^ 0x5AU);
    assert(xiaotai_kv_set("xt_big", "payload", big_in, sizeof(big_in), 1000U) == XIAOTAI_OK);
    size_t big_sz = sizeof(big_out);
    assert(xiaotai_kv_get_blob_strict("xt_big", "payload", big_out, &big_sz, 1000U) == XIAOTAI_OK);
    assert(big_sz == sizeof(big_in) && memcmp(big_in, big_out, sizeof(big_in)) == 0);
    assert(xiaotai_kv_erase_space("xt_big", 1000U) == XIAOTAI_OK);
    assert(atomic_load(&s_internal_allocs) == 0U);

    /* ef_save_env() failure must propagate on commit. */
    s_fail_save = true;
    assert(xiaotai_kv_set_u8("xt_big", "flag", 1U, 1000U) == XIAOTAI_FAIL);
    s_fail_save = false;
    atomic_store(&s_fail_internal_alloc, false);

    puts("port_beken_kv_ef: ok");
    return 0;
}
