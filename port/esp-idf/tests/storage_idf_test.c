// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "esp_partition.h"
#include "kv_backend.h"
#include "nvs_flash.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/scratch.h"

static int stack_error, opens, probes;
static const esp_partition_t part = {.size = XIAOTAI_SCRATCH_SECTOR};

xiaotai_err_t xiaotai_require_internal_stack(const char *op)
{
    assert(op);
    return stack_error;
}

esp_err_t nvs_open(const char *space, nvs_open_mode_t mode, nvs_handle_t *out)
{
    assert(!strcmp(space, "test") && mode == NVS_READONLY);
    ++opens;
    *out = 42;
    return ESP_OK;
}

const esp_partition_t *esp_partition_find_first(int type, int subtype, const char *label)
{
    assert(type == ESP_PARTITION_TYPE_DATA && subtype == ESP_PARTITION_SUBTYPE_ANY);
    assert(!strcmp(label, XIAOTAI_SCRATCH_PARTITION));
    /* Replay a second caller between discovery and publication. */
    if (++probes == 1) {
        size_t size = xiaotai_scratch_size();
        assert(size == part.size);
    }
    return &part;
}

int main(void)
{
    xiaotai_kv_handle_t h = 7;
    stack_error = XIAOTAI_ERR_INVALID_STATE;
    int result = xiaotai_kv_backend_open("test", false, &h);
    assert(result == stack_error);
    result = xiaotai_kv_backend_open("test", true, &h);
    assert(result == stack_error);
    assert(!opens && h == 7);
    stack_error = 0;
    result = xiaotai_kv_backend_open("test", false, &h);
    assert(!result && h == 42 && opens == 1);
    size_t size = xiaotai_scratch_size();
    assert(size == part.size);
    int count = probes;
    size = xiaotai_scratch_size();
    assert(size == part.size && probes == count);
    return 0;
}

/* All other flash operations are unexpected. */
esp_err_t nvs_flash_init(void) { abort(); }
void nvs_close(nvs_handle_t h) { (void)h; abort(); }
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; abort(); }
esp_err_t nvs_erase_all(nvs_handle_t h) { (void)h; abort(); }
esp_err_t nvs_erase_key(nvs_handle_t h, const char *k) { (void)h; (void)k; abort(); }
#define UNEXPECTED(name, type) \
    esp_err_t nvs_##name(nvs_handle_t h, const char *k, type v) \
    { (void)h; (void)k; (void)v; abort(); }
UNEXPECTED(find_key, nvs_type_t *)
UNEXPECTED(set_str, const char *)
#define INT_OPS(name, type) UNEXPECTED(get_##name, type *) UNEXPECTED(set_##name, type)
INT_OPS(u8, uint8_t)
INT_OPS(i8, int8_t)
INT_OPS(u16, uint16_t)
INT_OPS(i16, int16_t)
INT_OPS(u32, uint32_t)
INT_OPS(i32, int32_t)
INT_OPS(u64, uint64_t)
INT_OPS(i64, int64_t)
esp_err_t nvs_get_str(nvs_handle_t h, const char *k, char *v, size_t *n)
{ (void)h; (void)k; (void)v; (void)n; abort(); }
esp_err_t nvs_get_blob(nvs_handle_t h, const char *k, void *v, size_t *n)
{ (void)h; (void)k; (void)v; (void)n; abort(); }
esp_err_t nvs_set_blob(nvs_handle_t h, const char *k, const void *v, size_t n)
{ (void)h; (void)k; (void)v; (void)n; abort(); }
esp_err_t esp_partition_read(const esp_partition_t *p, size_t off, void *v, size_t n)
{ (void)p; (void)off; (void)v; (void)n; abort(); }
esp_err_t esp_partition_write(const esp_partition_t *p, size_t off, const void *v, size_t n)
{ (void)p; (void)off; (void)v; (void)n; abort(); }
esp_err_t esp_partition_erase_range(const esp_partition_t *p, size_t off, size_t n)
{ (void)p; (void)off; (void)n; abort(); }
