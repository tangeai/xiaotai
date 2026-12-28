// SPDX-License-Identifier: MIT
#include "bus_host.h"
#include "xiaotai/port/mem.h"
#include <assert.h>
#include <string.h>

static _Alignas(128) unsigned char data[256];

#ifdef TEST_CACHE_IDF
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_private/esp_cache_private.h"
#include "esp_psram.h"

static bool external = true;
static size_t alignment = 64;
static int calls, flags_seen;
static esp_err_t sync_result;

bool esp_psram_is_initialized(void) { return external; }

esp_err_t esp_cache_get_alignment(uint32_t caps, size_t *out)
{
    assert(caps == MALLOC_CAP_SPIRAM);
    *out = alignment;
    return alignment ? ESP_OK : ESP_FAIL;
}

bool esp_ptr_external_ram(const void *p)
{
    return (uintptr_t)p >= (uintptr_t)data && (uintptr_t)p < (uintptr_t)(data + sizeof(data));
}

esp_err_t esp_cache_msync(void *addr, size_t size, int flags)
{
    ++calls;
    flags_seen = flags;
    if (flags & ESP_CACHE_MSYNC_FLAG_UNALIGNED)
        assert(addr == data + 1 && size == 17);
    else
        assert(addr == data && size == 64);
    return sync_result;
}
#endif

int main(void)
{
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_CACHE);
    assert(cap && cap->major == 1 && cap->minor == 0 && cap->limit == 64);
    assert(cap->features == (XIAOTAI_CACHE_BULK | XIAOTAI_CACHE_PARTIAL_CLEAN));
    assert(cap->ops_size == sizeof(xiaotai_cache_ops_t));
    const xiaotai_cache_ops_t *ops = cap->ops;
    assert(ops->clean(NULL, 64) == XIAOTAI_ERR_INVALID_ARG);
    assert(ops->invalidate(NULL, 64) == XIAOTAI_ERR_INVALID_ARG);
    assert(ops->clean(data, 0) == XIAOTAI_ERR_INVALID_SIZE);
    assert(ops->invalidate(data, 0) == XIAOTAI_ERR_INVALID_SIZE);
    assert(ops->clean((void *)(UINTPTR_MAX - 1), 8) == XIAOTAI_ERR_INVALID_SIZE);
    assert(ops->invalidate((void *)(UINTPTR_MAX - 63), 128) == XIAOTAI_ERR_INVALID_SIZE);
    assert(ops->invalidate(data + 1, 64) == XIAOTAI_ERR_INVALID_ARG);
    assert(ops->invalidate(data, 63) == XIAOTAI_ERR_INVALID_SIZE);
#ifdef TEST_CACHE_IDF
    assert(ops->clean(data + 192, 128) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(ops->invalidate(data + 256, 64) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(!calls);
#endif
    memset(data, 42, sizeof(data));
    assert(ops->clean(data, 64) == XIAOTAI_OK);
#ifdef TEST_CACHE_IDF
    assert(flags_seen == (ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_TYPE_DATA));
#endif
    assert(ops->clean(data + 1, 17) == XIAOTAI_OK);
    assert(data[0] == 42 && data[18] == 42);
#ifdef TEST_CACHE_IDF
    assert(flags_seen == (ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_TYPE_DATA |
                          ESP_CACHE_MSYNC_FLAG_UNALIGNED));
#endif
    assert(ops->invalidate(data, 64) == XIAOTAI_OK);
#ifdef TEST_CACHE_IDF
    assert(flags_seen == (ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_TYPE_DATA));
    assert(calls == 3);
    sync_result = ESP_FAIL;
    assert(ops->clean(data, 64) == XIAOTAI_FAIL);
    assert(ops->invalidate(data, 64) == XIAOTAI_FAIL);
    external = false;
    assert(!xiaotai_chip_query(XIAOTAI_CHIP_CACHE));
    external = true;
    alignment = 0;
    assert(!xiaotai_chip_query(XIAOTAI_CHIP_CACHE));
    alignment = 48;
    assert(!xiaotai_chip_query(XIAOTAI_CHIP_CACHE));
    alignment = 128;
    assert(xiaotai_chip_query(XIAOTAI_CHIP_CACHE)->limit == 128 && cap->limit == 64);
#endif
    return 0;
}
