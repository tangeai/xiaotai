// SPDX-License-Identifier: MIT
#include "cache_internal.h"
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_private/esp_cache_private.h"
#include "esp_psram.h"

static xiaotai_err_t sync_data(void *data, uint32_t bytes, bool invalidate)
{
    const xiaotai_chip_cap_t *cap = bus_cache_query();
    if (!cap) return XIAOTAI_FAIL;
    const xiaotai_err_t err = cache_validate(data, bytes, cap->limit, invalidate);
    if (err != XIAOTAI_OK) return err;
    if (!esp_ptr_external_ram(data) || !esp_ptr_external_ram((void *)((uintptr_t)data + bytes - 1U)))
        return XIAOTAI_ERR_NOT_SUPPORTED;

    int flags = ESP_CACHE_MSYNC_FLAG_TYPE_DATA |
                (invalidate ? ESP_CACHE_MSYNC_FLAG_DIR_M2C : ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    if (!invalidate && ((uintptr_t)data % cap->limit || bytes % cap->limit))
        flags |= ESP_CACHE_MSYNC_FLAG_UNALIGNED;
    return esp_cache_msync(data, bytes, flags) == ESP_OK ? XIAOTAI_OK : XIAOTAI_FAIL;
}

static xiaotai_err_t clean(const void *data, uint32_t bytes)
{
    return sync_data((void *)data, bytes, false);
}

static xiaotai_err_t invalidate(void *data, uint32_t bytes)
{
    return sync_data(data, bytes, true);
}

const xiaotai_chip_cap_t *bus_cache_query(void)
{
    /* Never mutate a published descriptor, even during concurrent discovery. */
    static const xiaotai_cache_ops_t ops = {clean, invalidate};
    static const xiaotai_chip_cap_t lines[] = {
        CACHE_CAP(16, ops), CACHE_CAP(32, ops), CACHE_CAP(64, ops), CACHE_CAP(128, ops)};
    size_t alignment = 0;
    if (!esp_psram_is_initialized() ||
        esp_cache_get_alignment(MALLOC_CAP_SPIRAM, &alignment) != ESP_OK) return NULL;
    for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); ++i)
        if (lines[i].limit == alignment) return &lines[i];
    return NULL;
}
