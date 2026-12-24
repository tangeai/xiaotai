// SPDX-License-Identifier: MIT
/* xiaotai/port/mem.h on Beken BK7258 (Armino SMP).
 *
 * - XIAOTAI_MEM_BULK allocates from PSRAM (psram_malloc) when external RAM is
 *   present and never silently falls back to internal SRAM (matching esp-idf).
 * - XIAOTAI_MEM_INTERNAL and XIAOTAI_MEM_DMA allocate from internal SRAM
 *   (os_malloc).
 * - Every allocation stores a compact aligned header so xiaotai_mem_aligned()
 *   and xiaotai_mem_free() work uniformly without leaking or misrouting across
 *   SRAM and PSRAM heaps. */
#include "xiaotai/port/mem.h"
#include "bk_internal.h"

#include <os/mem.h>
#include <os/os.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>
#include "xiaotai/port/os.h"

#define BK_MEM_HDR_MAGIC 0x5854424BU /* "XTBK" */
#define BK_PSRAM_BASE_ADDR 0x60000000U
#define BK_PSRAM_END_ADDR  0x64000000U

typedef struct {
    void *raw;
    uint32_t magic;
    uint32_t external;
} bk_mem_hdr_t;

static atomic_uint s_failures XIAOTAI_BK_SPINLOCK_ATTR;
static size_t s_min_largest[3];
static unsigned s_sampled_mask;
static uint32_t s_samples;

static bool is_power_of_two(size_t n)
{
    return n != 0U && (n & (n - 1U)) == 0U;
}

bool xiaotai_mem_has_external(void)
{
    return rtos_get_psram_total_heap_size() > 0U;
}

bool xiaotai_mem_is_external(const void *pointer)
{
    if (!pointer) return false;
#ifdef XIAOTAI_BEKEN_HOST_TEST
    const bk_mem_hdr_t *hdr = ((const bk_mem_hdr_t *)pointer) - 1;
    if (hdr->magic == BK_MEM_HDR_MAGIC) return hdr->external != 0U;
    return false;
#else
    const uintptr_t addr = (uintptr_t)pointer;
    return addr >= (uintptr_t)BK_PSRAM_BASE_ADDR && addr < (uintptr_t)BK_PSRAM_END_ADDR;
#endif
}

static void *alloc_impl(xiaotai_mem_kind_t kind, size_t alignment, size_t size, bool zero)
{
    if (!is_power_of_two(alignment)) return NULL;
    if (alignment < _Alignof(bk_mem_hdr_t)) alignment = _Alignof(bk_mem_hdr_t);

    const size_t overhead = sizeof(bk_mem_hdr_t) + alignment - 1U;
    if (size > SIZE_MAX - overhead) {
        atomic_fetch_add_explicit(&s_failures, 1U, memory_order_relaxed);
        return NULL;
    }
    const size_t total = size + overhead;
    const bool use_psram = (kind == XIAOTAI_MEM_BULK) && xiaotai_mem_has_external();

    void *raw = use_psram ? psram_malloc(total) : os_malloc(total);
    if (!raw) {
        atomic_fetch_add_explicit(&s_failures, 1U, memory_order_relaxed);
        return NULL;
    }

    const uintptr_t base = (uintptr_t)raw + sizeof(bk_mem_hdr_t);
    const uintptr_t aligned = (base + (alignment - 1U)) & ~(uintptr_t)(alignment - 1U);
    bk_mem_hdr_t *hdr = ((bk_mem_hdr_t *)aligned) - 1;
    hdr->raw = raw;
    hdr->magic = BK_MEM_HDR_MAGIC;
    hdr->external = use_psram ? 1U : 0U;

    void *user = (void *)aligned;
    if (zero && size > 0U) memset(user, 0, size);
    return user;
}

void *xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size)
{
    return alloc_impl(kind, _Alignof(max_align_t), size, false);
}

void *xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size)
{
    if (count != 0U && size > SIZE_MAX / count) {
        atomic_fetch_add_explicit(&s_failures, 1U, memory_order_relaxed);
        return NULL;
    }
    return alloc_impl(kind, _Alignof(max_align_t), count * size, true);
}

void *xiaotai_mem_aligned(xiaotai_mem_kind_t kind, size_t alignment, size_t size)
{
    return alloc_impl(kind, alignment, size, false);
}

void xiaotai_mem_free(void *pointer)
{
    if (!pointer) return;
    bk_mem_hdr_t *hdr = ((bk_mem_hdr_t *)pointer) - 1;
    void *raw = hdr->raw;
    const bool external = hdr->external != 0U;
    hdr->magic = 0U;
    if (external) {
        psram_free(raw);
    } else {
        os_free(raw);
    }
}

static size_t note_largest(xiaotai_mem_kind_t kind, size_t largest)
{
    const unsigned idx = (unsigned)kind < 3U ? (unsigned)kind : (unsigned)XIAOTAI_MEM_INTERNAL;
    if (!(s_sampled_mask & (1U << idx)) || largest < s_min_largest[idx]) {
        s_min_largest[idx] = largest;
    }
    s_sampled_mask |= (1U << idx);
    return s_min_largest[idx];
}

void xiaotai_mem_stats(xiaotai_mem_kind_t kind, xiaotai_mem_stats_t *stats)
{
    if (!stats) return;
    const bool use_psram = (kind == XIAOTAI_MEM_BULK) && xiaotai_mem_has_external();
    if (use_psram) {
        stats->total = rtos_get_psram_total_heap_size();
        stats->free = rtos_get_psram_free_heap_size();
        stats->minimum_free = rtos_get_psram_minimum_free_heap_size();
    } else {
        stats->total = rtos_get_total_heap_size();
        stats->free = rtos_get_free_heap_size();
        stats->minimum_free = rtos_get_minimum_free_heap_size();
    }
    stats->largest_block = stats->free;
    stats->minimum_largest_block = note_largest(kind, stats->largest_block);
    stats->samples = s_samples;
}

void xiaotai_mem_sample(void)
{
    for (unsigned kind = 0U; kind < 3U; ++kind) {
        xiaotai_mem_stats_t st;
        xiaotai_mem_stats((xiaotai_mem_kind_t)kind, &st);
    }
    if (s_samples != UINT32_MAX) ++s_samples;
}

void xiaotai_mem_watermarks_start(void)
{
}

xiaotai_err_t xiaotai_mem_rtc_stats(xiaotai_mem_rtc_stats_t *stats)
{
    if (!stats) return XIAOTAI_ERR_INVALID_ARG;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

void xiaotai_mem_failure(xiaotai_mem_failure_t *failure)
{
    if (!failure) return;
    memset(failure, 0, sizeof(*failure));
    failure->installed = false;
    failure->error = XIAOTAI_ERR_NOT_SUPPORTED;
    failure->failures = atomic_load_explicit(&s_failures, memory_order_relaxed);
}

xiaotai_err_t xiaotai_mem_trace_start(void) { return XIAOTAI_ERR_NOT_SUPPORTED; }
xiaotai_err_t xiaotai_mem_trace_stop(void) { return XIAOTAI_ERR_NOT_SUPPORTED; }
xiaotai_err_t xiaotai_mem_trace_dump(xiaotai_port_write_fn_t write, void *ctx)
{
    (void)write;
    (void)ctx;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
