// SPDX-License-Identifier: MIT
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysinfo.h>

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static xiaotai_mem_failure_t failure = {.installed = true};
static size_t minimum;
static uint32_t samples;

static void *checked(void *ptr, size_t size)
{
    if (!ptr && size) {
        pthread_mutex_lock(&mutex);
        if (!failure.has_first) {
            failure.has_first = true;
            failure.first_at_us = xiaotai_time_us();
            failure.requested_size = size;
            failure.error = XIAOTAI_ERR_NO_MEM;
        }
        failure.failures++;
        pthread_mutex_unlock(&mutex);
    }
    return ptr;
}

void *xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size)
{
    /* DMA memory is owned by its device driver. No anonymous heap allocation
     * can promise a physical address or coherent transfers. */
    if (kind == XIAOTAI_MEM_DMA) return NULL;
    return checked(malloc(size), size);
}

void *xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t n, size_t size)
{
    if (kind == XIAOTAI_MEM_DMA) return NULL;
    if (size && n > SIZE_MAX / size) return checked(NULL, SIZE_MAX);
    return checked(calloc(n, size), n * size);
}

void *xiaotai_mem_aligned(xiaotai_mem_kind_t kind, size_t alignment, size_t size)
{
    if (kind == XIAOTAI_MEM_DMA || !alignment || (alignment & (alignment-1))) return NULL;
    if (alignment < sizeof(void *)) alignment = sizeof(void *);
    void *p = NULL;
    if (posix_memalign(&p, alignment, size)) return checked(NULL, size);
    return p;
}

void xiaotai_mem_free(void *ptr) { free(ptr); }
bool xiaotai_mem_has_external(void) { return false; }
bool xiaotai_mem_is_external(const void *p) { (void)p; return false; }

void xiaotai_mem_stats(xiaotai_mem_kind_t kind, xiaotai_mem_stats_t *stats)
{
    if (!stats) return;
    *stats = (xiaotai_mem_stats_t){0};
    struct sysinfo info;
    if (kind == XIAOTAI_MEM_DMA || sysinfo(&info)) return;
    stats->total = info.totalram * info.mem_unit;
    stats->free = info.freeram * info.mem_unit;
    pthread_mutex_lock(&mutex);
    if (!samples || stats->free < minimum) minimum = stats->free;
    stats->minimum_free = minimum;
    stats->samples = ++samples;
    pthread_mutex_unlock(&mutex);
}

void xiaotai_mem_sample(void)
{
    xiaotai_mem_stats_t stats;
    xiaotai_mem_stats(XIAOTAI_MEM_INTERNAL, &stats);
}

void xiaotai_mem_watermarks_start(void)
{
    pthread_mutex_lock(&mutex);
    samples = 0;
    pthread_mutex_unlock(&mutex);
    xiaotai_mem_sample();
}

xiaotai_err_t xiaotai_mem_rtc_stats(xiaotai_mem_rtc_stats_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_mem_stats_t st;
    xiaotai_mem_stats(XIAOTAI_MEM_INTERNAL, &st);
    *out = (xiaotai_mem_rtc_stats_t){.free = st.free, .minimum_free = st.minimum_free};
    return XIAOTAI_OK;
}

void xiaotai_mem_failure(xiaotai_mem_failure_t *out)
{
    if (!out) return;
    pthread_mutex_lock(&mutex);
    *out = failure;
    pthread_mutex_unlock(&mutex);
}
xiaotai_err_t xiaotai_mem_trace_start(void) { return XIAOTAI_ERR_NOT_SUPPORTED; }
xiaotai_err_t xiaotai_mem_trace_stop(void) { return XIAOTAI_ERR_NOT_SUPPORTED; }
xiaotai_err_t xiaotai_mem_trace_dump(xiaotai_port_write_fn_t write, void *ctx)
{
    (void)write;
    (void)ctx;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
