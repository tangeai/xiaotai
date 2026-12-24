// SPDX-License-Identifier: MIT
/* Host unit test for port/beken/kv_ef.c (EasyFlash KV backend) wired directly
 * underneath port/common/kv_worker.c. */
#include "kv_backend.h"
#include "xiaotai/port/kv.h"
#include <easyflash.h>

#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/* ----------------------------------------------------- mock EasyFlash store */

#define MOCK_EF_MAX_ENTRIES 128U
#define MOCK_EF_KEY_MAX 96U
#define MOCK_EF_VAL_MAX 2048U

typedef struct {
    bool used;
    char key[MOCK_EF_KEY_MAX];
    size_t size;
    uint8_t data[MOCK_EF_VAL_MAX];
} mock_ef_entry_t;

static mock_ef_entry_t s_ef[MOCK_EF_MAX_ENTRIES];
static int s_ef_init_calls;

EfErrCode easyflash_init(void)
{
    ++s_ef_init_calls;
    return EF_NO_ERR;
}

size_t ef_get_env_blob(const char *key, void *value_buf, size_t buf_len, size_t *saved_value_len)
{
    if (!key) return 0U;
    for (size_t i = 0U; i < MOCK_EF_MAX_ENTRIES; ++i) {
        if (s_ef[i].used && strcmp(s_ef[i].key, key) == 0) {
            if (saved_value_len) *saved_value_len = s_ef[i].size;
            if (!value_buf || buf_len == 0U) return 0U;
            const size_t copy = s_ef[i].size < buf_len ? s_ef[i].size : buf_len;
            memcpy(value_buf, s_ef[i].data, copy);
            return copy;
        }
    }
    if (saved_value_len) *saved_value_len = 0U;
    return 0U;
}

EfErrCode ef_set_env_blob(const char *key, const void *value_buf, size_t buf_len)
{
    if (!key || strlen(key) >= MOCK_EF_KEY_MAX || buf_len > MOCK_EF_VAL_MAX) return EF_WRITE_ERR;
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
    if (!key) return EF_ENV_NAME_ERR;
    for (size_t i = 0U; i < MOCK_EF_MAX_ENTRIES; ++i) {
        if (s_ef[i].used && strcmp(s_ef[i].key, key) == 0) {
            s_ef[i].used = false;
            return EF_NO_ERR;
        }
    }
    return EF_ENV_NAME_ERR;
}

int main(void)
{
    xiaotai_err_t local_err = XIAOTAI_FAIL;
    assert(xiaotai_kv_init_boot(&local_err) == XIAOTAI_OK);
    assert(s_ef_init_calls == 1);

    /* String, blob, and integer round-trip through kv_worker -> kv_ef. */
    const uint8_t blob_in[5] = {0xDE, 0xAD, 0xBE, 0xEF, 0x42};
    assert(xiaotai_kv_set_str("wifi", "ssid", "XiaoTaiAP", 1000U) == XIAOTAI_OK);
    assert(xiaotai_kv_set("wifi", "blob", blob_in, sizeof(blob_in), 1000U) == XIAOTAI_OK);
    assert(xiaotai_kv_set_u8("wifi", "vol", 7U, 1000U) == XIAOTAI_OK);
    assert(xiaotai_kv_set_str("other", "keep", "stay", 1000U) == XIAOTAI_OK);
    assert(xiaotai_kv_flush(1000U) == XIAOTAI_OK);

    char str_out[32] = {0};
    assert(xiaotai_kv_get_str("wifi", "ssid", str_out, sizeof(str_out), 1000U) == XIAOTAI_OK);
    assert(strcmp(str_out, "XiaoTaiAP") == 0);

    uint8_t blob_out[16] = {0};
    size_t blob_sz = sizeof(blob_out);
    assert(xiaotai_kv_get_blob_strict("wifi", "blob", blob_out, &blob_sz, 1000U) == XIAOTAI_OK);
    assert(blob_sz == sizeof(blob_in) && memcmp(blob_out, blob_in, sizeof(blob_in)) == 0);

    uint8_t vol = 0U;
    assert(xiaotai_kv_get_u8("wifi", "vol", &vol, 1000U) == XIAOTAI_OK && vol == 7U);

    /* Strict type separation: reading a string key as a strict blob must fail INVALID_ARG. */
    blob_sz = sizeof(blob_out);
    assert(xiaotai_kv_get_blob_strict("wifi", "ssid", blob_out, &blob_sz, 1000U) == XIAOTAI_ERR_INVALID_ARG);

    /* Buffer too small reports INVALID_SIZE and required size. */
    uint8_t tiny[2] = {0};
    size_t tiny_sz = sizeof(tiny);
    assert(xiaotai_kv_get("wifi", "blob", tiny, &tiny_sz, 1000U) == XIAOTAI_ERR_INVALID_SIZE);
    assert(tiny_sz == sizeof(blob_in));

    /* Erase single key and verify absent. */
    assert(xiaotai_kv_erase("wifi", "vol", 1000U) == XIAOTAI_OK);
    assert(xiaotai_kv_get_u8("wifi", "vol", &vol, 1000U) == XIAOTAI_ERR_NOT_FOUND);

    /* Erase entire namespace "wifi" without touching "other". */
    assert(xiaotai_kv_erase_space("wifi", 1000U) == XIAOTAI_OK);
    assert(xiaotai_kv_get_str("wifi", "ssid", str_out, sizeof(str_out), 1000U) == XIAOTAI_ERR_NOT_FOUND);
    assert(xiaotai_kv_get_str("other", "keep", str_out, sizeof(str_out), 1000U) == XIAOTAI_OK);
    assert(strcmp(str_out, "stay") == 0);

    puts("port_beken_kv_ef: ok");
    return 0;
}
