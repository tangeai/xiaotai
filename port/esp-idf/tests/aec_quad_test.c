// SPDX-License-Identifier: MIT
#include "aec_internal.h"
#include "esp_aec.h"
#include "esp_heap_caps.h"
#include "xiaotai/port/mem.h"
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static size_t available, largest;
static bool pcm_fail, filter_fail, low_after, dma_fail;
static unsigned allocations, filters, logs;
static char line[512];
static aec_handle_t handle;

void test_log(const char *tag, const char *fmt, ...)
{
    assert(tag);
    va_list args;
    va_start(args, fmt);
    vsnprintf(line, sizeof line, fmt, args);
    va_end(args);
    ++logs;
}

size_t heap_caps_get_free_size(unsigned caps) { (void)caps; return available; }
size_t heap_caps_get_largest_free_block(unsigned caps)
{
    return (caps & MALLOC_CAP_DMA) && dma_fail && filters ? 8191 : largest;
}
bool xiaotai_mem_has_external(void) { return true; }
void *xiaotai_mem_aligned(xiaotai_mem_kind_t kind, size_t alignment, size_t size)
{
    if (kind == XIAOTAI_MEM_INTERNAL && pcm_fail) return NULL;
    ++allocations;
    return aligned_alloc(alignment, size);
}
void xiaotai_mem_free(void *p) { --allocations; free(p); }
const char *aec_get_mode_string(int mode) { (void)mode; return "fd"; }
const char *aec_get_nlp_string(int level) { (void)level; return "aggr"; }
aec_handle_t *aec_create_from_config(aec_config_t *cfg)
{
    assert(cfg->filter_length == 4 && cfg->mode == AEC_MODE_FD_LOW_COST);
    if (cfg->caps & MALLOC_CAP_INTERNAL) {
        assert(available >= 156 * 1024 && largest >= 16384);
        if (filter_fail) return NULL;
        available = low_after ? 57343 : 57344;
    }
    ++filters;
    return &handle;
}
int aec_get_chunksize(aec_handle_t *h) { assert(h == &handle); return 512; }
void aec_destroy(aec_handle_t *h) { assert(h == &handle); --filters; }
void aec_process(aec_handle_t *h, int16_t *m, int16_t *r, int16_t *o)
{
    (void)h; (void)m; (void)r; (void)o;
}
int64_t xiaotai_time_us(void) { return 0; }

static void check(size_t bytes, size_t block, const char *reason)
{
    xt_aec_device_t *d;
    available = bytes;
    largest = block;
    logs = 0;
    assert(!xt_aec_create(&d));
    assert(logs == 1 && strstr(line, reason));
    assert(strstr(line, strstr(reason, "=ok") ? "mem=internal" : "mem=external"));
    assert(strstr(line, "before_free=") && strstr(line, "before_largest="));
    assert(strstr(line, "after_free=") && strstr(line, "after_largest="));
    assert(!xt_aec_destroy(d) && !filters && !allocations);
}

int main(void)
{
    const size_t budget = 156 * 1024;
    check(93783, 53248, "fallback_reason=low_before");
    check(budget - 1, 53248, "fallback_reason=low_before");
    check(budget, 16383, "fallback_reason=fragmented");
    check(budget, 53248, "fallback_reason=ok");
    pcm_fail = true;
    check(budget, 53248, "fallback_reason=pcm_fail");
    pcm_fail = false;
    filter_fail = true;
    check(budget, 53248, "fallback_reason=filter_fail");
    filter_fail = false;
    low_after = true;
    check(budget, 53248, "fallback_reason=low_after");
    low_after = false;
    dma_fail = true;
    check(budget, 53248, "fallback_reason=low_after");
    return 0;
}
