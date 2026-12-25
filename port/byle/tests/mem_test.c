// SPDX-License-Identifier: MIT
#include "mock_mem.h"
#include "xiaotai/port/mem.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void *heap_block, *dma_block;
static bool locked, fail_heap, fail_dma;
static unsigned calls;

void spin_lock(unsigned *lock) { assert(!locked && !*lock); locked = true; *lock = 1; }
void spin_unlock(unsigned *lock) { assert(locked && *lock); *lock = 0; locked = false; }

static void *acquire(void **slot, size_t size, bool fail)
{
    assert(!locked && !*slot && size && size < 4096);
    ++calls;
    if (fail) return NULL;
    *slot = malloc(size);
    assert(*slot);
    return memset(*slot, 0xa5, size);
}

static void release(void **slot, void *ptr)
{
    assert(!locked && ptr && *slot == ptr);
    free(ptr);
    *slot = NULL;
}

void *mock_heap_alloc(size_t size) { return acquire(&heap_block, size, fail_heap); }
void mock_heap_free(void *ptr) { release(&heap_block, ptr); }
void *dma_malloc(size_t size) { return acquire(&dma_block, size, fail_dma); }
void dma_free(void *ptr) { release(&dma_block, ptr); }

static void check_allocations(xiaotai_mem_kind_t kind)
{
    unsigned char *p = xiaotai_mem_alloc(kind, 37);
    assert(p && (uintptr_t)p % _Alignof(max_align_t) == 0);
    assert((kind == XIAOTAI_MEM_DMA) ? dma_block && !heap_block : heap_block && !dma_block);
    assert(!xiaotai_mem_is_external(p + 1));
    memset(p, 0x5a, 37);
    xiaotai_mem_free(p);

    p = xiaotai_mem_calloc(kind, 13, 7);
    assert(p && (uintptr_t)p % _Alignof(max_align_t) == 0);
    for (size_t i = 0; i < 91; ++i) assert(!p[i]);
    xiaotai_mem_free(p);

    for (size_t a = 1; a <= 512; a *= 2) {
        p = xiaotai_mem_aligned(kind, a, 129);
        assert(p && (uintptr_t)p % a == 0);
        assert(kind == XIAOTAI_MEM_DMA ? dma_block != NULL : heap_block != NULL);
        memset(p, 0x3c, 129);
        xiaotai_mem_free(p);
    }
    assert(!heap_block && !dma_block);
}

static void check_failures(void)
{
    const unsigned before = calls;
    xiaotai_mem_free(NULL);
    assert(!xiaotai_mem_alloc((xiaotai_mem_kind_t)99, 1));
    assert(!xiaotai_mem_alloc(XIAOTAI_MEM_DMA, 0));
    assert(!xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 0, 7));
    assert(!xiaotai_mem_calloc(XIAOTAI_MEM_BULK, SIZE_MAX / 2 + 1, 2));
    assert(!xiaotai_mem_alloc(XIAOTAI_MEM_BULK, SIZE_MAX));
    assert(!xiaotai_mem_aligned(XIAOTAI_MEM_DMA, 0, 1));
    assert(!xiaotai_mem_aligned(XIAOTAI_MEM_INTERNAL, 3, 32));
    assert(!xiaotai_mem_aligned(XIAOTAI_MEM_BULK, 256, SIZE_MAX - 128));
    assert(!xiaotai_mem_aligned(XIAOTAI_MEM_DMA, SIZE_MAX / 2 + 1, 1));
    /* Host size_t can be wider than the SDK's page rounding arithmetic. */
    assert(!xiaotai_mem_alloc(XIAOTAI_MEM_DMA, UINT32_MAX - 80));
    assert(calls == before);

    fail_heap = true;
    assert(!xiaotai_mem_alloc(XIAOTAI_MEM_BULK, 7));
    assert(!xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 3, 5));
    fail_heap = false;
    fail_dma = true;
    assert(!xiaotai_mem_aligned(XIAOTAI_MEM_DMA, 32, 11));
    fail_dma = false;
    assert(calls == before + 3 && !heap_block && !dma_block);

    void *a = xiaotai_mem_alloc(XIAOTAI_MEM_DMA, 31);
    void *b = xiaotai_mem_alloc(XIAOTAI_MEM_INTERNAL, 13);
    assert(a && b);
    xiaotai_mem_free(a);
    assert(!dma_block && heap_block);
    xiaotai_mem_free(b);
}

static void check_diagnostics(void)
{
    xiaotai_mem_stats_t st;
    xiaotai_mem_stats(XIAOTAI_MEM_BULK, &st);
    assert(st.free == 98304 && st.minimum_free == 73728 && !st.samples);
    xiaotai_mem_sample();
    xiaotai_mem_watermarks_start();
    xiaotai_mem_sample();
    xiaotai_mem_stats(XIAOTAI_MEM_INTERNAL, &st);
    assert(st.free == 98304 && st.minimum_free == 73728 && st.samples == 2);
    assert(!st.total && !st.largest_block && !st.minimum_largest_block);
    xiaotai_mem_stats(XIAOTAI_MEM_DMA, &st);
    assert(st.free == 27648 && st.samples == 2);
    assert(!st.minimum_free && !st.total && !st.largest_block && !st.minimum_largest_block);
    xiaotai_mem_stats((xiaotai_mem_kind_t)-1, &st);
    assert(!st.free && !st.samples);
    xiaotai_mem_stats(XIAOTAI_MEM_INTERNAL, NULL);

    xiaotai_mem_failure_t fail;
    memset(&fail, 0xa5, sizeof(fail));
    xiaotai_mem_failure(&fail);
    assert(!fail.installed && fail.error == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(!fail.failures && !fail.has_first && !fail.function[0] && !fail.task[0]);
    xiaotai_mem_failure(NULL);
    xiaotai_mem_rtc_stats_t rtc = {1, 2, 3};
    assert(xiaotai_mem_rtc_stats(NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_mem_rtc_stats(&rtc) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(!rtc.free && !rtc.largest_block && !rtc.minimum_free);
    assert(xiaotai_mem_trace_start() == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(xiaotai_mem_trace_stop() == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(xiaotai_mem_trace_dump(NULL, NULL) == XIAOTAI_ERR_NOT_SUPPORTED);
}

int main(void)
{
    assert(!xiaotai_mem_has_external() && !xiaotai_mem_is_external(NULL));
    check_allocations(XIAOTAI_MEM_BULK);
    check_allocations(XIAOTAI_MEM_INTERNAL);
    check_allocations(XIAOTAI_MEM_DMA);
    check_failures();
    check_diagnostics();
    assert(!locked && !heap_block && !dma_block);
    puts("BR28 heap, physical DMA, alignment and diagnostics passed");
}
