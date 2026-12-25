// SPDX-License-Identifier: MIT
/* BR28, ByleStudio SDK with TCFG_PSRAM_DEV_ENABLE disabled. */
#ifdef XIAOTAI_BYLE_MEM_SDK_HEADER
#include XIAOTAI_BYLE_MEM_SDK_HEADER
#else
#include "os/os_api.h"
#include "system/spinlock.h"
#include "system/malloc.h"

/* Exported by system.a (heap_mmu.c.o), absent from the uC/OS headers.
 * Physice is the SDK spelling. The value is already in bytes. */
extern unsigned int xPortGetFreeHeapSize(void);
extern unsigned int xPortGetMinimumEverFreeHeapSize(void);
extern unsigned int xPortGetPhysiceMemorySize(void);
#define BYLE_HEAP_ALLOC malloc
#define BYLE_HEAP_FREE free
#endif

#include "xiaotai/port/mem.h"
#include <string.h>

#if defined(TCFG_PSRAM_DEV_ENABLE) && TCFG_PSRAM_DEV_ENABLE
#error "BR28 external RAM requires a separate BULK allocation path"
#endif

/* Keep the SDK base and its matching release operation just before the
 * aligned payload. DMA must retain physical contiguity even under pressure. */
typedef struct {
    void *base;
    bool dma;
} allocation_t;

static bool known_kind(xiaotai_mem_kind_t kind)
{
    return kind == XIAOTAI_MEM_BULK || kind == XIAOTAI_MEM_INTERNAL || kind == XIAOTAI_MEM_DMA;
}

void *xiaotai_mem_aligned(xiaotai_mem_kind_t kind, size_t alignment, size_t size)
{
    if (!known_kind(kind) || !size || !alignment || (alignment & (alignment - 1U))) return NULL;
    if (alignment < _Alignof(allocation_t)) alignment = _Alignof(allocation_t);

    /* Bound the complete request before the SDK adds heap metadata or
     * rounds up to 128-byte pages with 32-bit arithmetic. */
    if (alignment > INT32_MAX) return NULL;
    const size_t overhead = sizeof(allocation_t) + alignment - 1U;
    if (size > INT32_MAX - overhead) return NULL;

    const bool dma = kind == XIAOTAI_MEM_DMA;
    void *base = dma ? dma_malloc(size + overhead) : BYLE_HEAP_ALLOC(size + overhead);
    if (!base) return NULL;

    unsigned char *start = (unsigned char *)base + sizeof(allocation_t);
    size_t padding = (0U - (uintptr_t)start) & (alignment - 1U);
    unsigned char *payload = start + padding;
    allocation_t *record = (allocation_t *)(payload - sizeof(allocation_t));
    record->base = base;
    record->dma = dma;
    return payload;
}

void *xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size)
{
    return xiaotai_mem_aligned(kind, _Alignof(max_align_t), size);
}

void *xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size)
{
    if (!count || size > SIZE_MAX / count) return NULL;
    void *p = xiaotai_mem_alloc(kind, count * size);
    if (p) memset(p, 0, count * size);
    return p;
}

void xiaotai_mem_free(void *pointer)
{
    if (!pointer) return;
    const allocation_t *record = (const allocation_t *)((unsigned char *)pointer - sizeof(allocation_t));
    if (record->dma) dma_free(record->base);
    else BYLE_HEAP_FREE(record->base);
}

bool xiaotai_mem_has_external(void) { return false; }
bool xiaotai_mem_is_external(const void *pointer)
{
    (void)pointer;
    return false;
}

static DEFINE_SPINLOCK(s_sample_lock);
static uint32_t s_samples;

void xiaotai_mem_sample(void)
{
    spin_lock(&s_sample_lock);
    if (s_samples != UINT32_MAX) ++s_samples;
    spin_unlock(&s_sample_lock);
}

void xiaotai_mem_stats(xiaotai_mem_kind_t kind, xiaotai_mem_stats_t *stats)
{
    if (!stats) return;
    memset(stats, 0, sizeof(*stats));
    if (!known_kind(kind)) return;

    /* No largest-block or total-capacity query for these two regions.
     * Physical bytes are shared with the MMU, not additional heap space. */
    if (kind == XIAOTAI_MEM_DMA) {
        stats->free = xPortGetPhysiceMemorySize();
    } else {
        stats->free = xPortGetFreeHeapSize();
        stats->minimum_free = xPortGetMinimumEverFreeHeapSize();
    }
    spin_lock(&s_sample_lock);
    stats->samples = s_samples;
    spin_unlock(&s_sample_lock);
}

void xiaotai_mem_watermarks_start(void)
{
    /* The SDK maintains the heap low water mark from boot. */
}

xiaotai_err_t xiaotai_mem_rtc_stats(xiaotai_mem_rtc_stats_t *stats)
{
    if (!stats) return XIAOTAI_ERR_INVALID_ARG;
    memset(stats, 0, sizeof(*stats));
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

void xiaotai_mem_failure(xiaotai_mem_failure_t *failure)
{
    /* Counting only port allocations would miss failures in SDK libraries. */
    if (!failure) return;
    memset(failure, 0, sizeof(*failure));
    failure->error = XIAOTAI_ERR_NOT_SUPPORTED;
}

xiaotai_err_t xiaotai_mem_trace_start(void) { return XIAOTAI_ERR_NOT_SUPPORTED; }
xiaotai_err_t xiaotai_mem_trace_stop(void) { return XIAOTAI_ERR_NOT_SUPPORTED; }
xiaotai_err_t xiaotai_mem_trace_dump(xiaotai_port_write_fn_t write, void *ctx)
{
    (void)write;
    (void)ctx;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
