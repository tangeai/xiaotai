// SPDX-License-Identifier: MIT
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysinfo.h>

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static size_t minimum;
static uint32_t samples;
static bool sampled;

void *xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size)
{
    /* DMA memory is owned by its device driver. No anonymous heap allocation
     * can promise a physical address or coherent transfers. */
    if (kind != XIAOTAI_MEM_BULK && kind != XIAOTAI_MEM_INTERNAL) return NULL;
    return malloc(size);
}

void *xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t n, size_t size)
{
    if (kind != XIAOTAI_MEM_BULK && kind != XIAOTAI_MEM_INTERNAL) return NULL;
    if (size && n > SIZE_MAX / size) return NULL;
    return calloc(n, size);
}

void *xiaotai_mem_aligned(xiaotai_mem_kind_t kind, size_t alignment, size_t size)
{
    if ((kind != XIAOTAI_MEM_BULK && kind != XIAOTAI_MEM_INTERNAL) || !alignment || (alignment & (alignment-1))) return NULL;
    if (alignment < sizeof(void *)) alignment = sizeof(void *);
    void *p = NULL;
    if (posix_memalign(&p, alignment, size)) return NULL;
    return p;
}

void xiaotai_mem_free(void *ptr) { free(ptr); }
bool xiaotai_mem_has_external(void) { return false; }
bool xiaotai_mem_is_external(const void *p) { (void)p; return false; }

/* A 32-bit process can run on a wider kernel. Read the native KiB counts
 * first so a truncated sysinfo.totalram cannot fall below freeram. */
static bool ram_bytes(uint64_t *total, uint64_t *available)
{
#if SIZE_MAX == UINT32_MAX
    int fd = open("/proc/meminfo", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        char text[192];
        const ssize_t n = read(fd, text, sizeof text - 1);
        close(fd);
        if (n > 0) {
            text[n] = 0;
            unsigned long long ram, free_kib;
            if (sscanf(text, "MemTotal: %llu kB MemFree: %llu kB", &ram, &free_kib) == 2 &&
                ram && ram <= UINT64_MAX / 1024 && free_kib <= ram) {
                *total = ram * 1024;
                *available = free_kib * 1024;
                return true;
            }
        }
    }
#endif
    struct sysinfo info;
    if (sysinfo(&info) || !info.mem_unit || info.freeram > info.totalram) return false;
    *total = (uint64_t)info.totalram * info.mem_unit;
    *available = (uint64_t)info.freeram * info.mem_unit;
    return true;
}

void xiaotai_mem_stats(xiaotai_mem_kind_t kind, xiaotai_mem_stats_t *stats)
{
    if (!stats) return;
    *stats = (xiaotai_mem_stats_t){0};
    uint64_t total, available;
    if ((kind != XIAOTAI_MEM_BULK && kind != XIAOTAI_MEM_INTERNAL) || !ram_bytes(&total, &available)) return;
    stats->total = total > SIZE_MAX ? SIZE_MAX : (size_t)total;
    stats->free = available > SIZE_MAX ? SIZE_MAX : (size_t)available;
    pthread_mutex_lock(&mutex);
    if (!sampled || stats->free < minimum) minimum = stats->free;
    sampled = true;
    stats->minimum_free = minimum;
    stats->samples = samples;
    pthread_mutex_unlock(&mutex);
}

void xiaotai_mem_sample(void)
{
    xiaotai_mem_stats_t stats;
    xiaotai_mem_stats(XIAOTAI_MEM_INTERNAL, &stats);
    pthread_mutex_lock(&mutex);
    if (samples < UINT32_MAX) ++samples;
    pthread_mutex_unlock(&mutex);
}

void xiaotai_mem_watermarks_start(void)
{
    /* No reserved pool on Linux. Keep the boot sample count and low water mark. */
}

xiaotai_err_t xiaotai_mem_rtc_stats(xiaotai_mem_rtc_stats_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = (xiaotai_mem_rtc_stats_t){0};
    /* No separately measurable RTC fast-memory heap on this platform. */
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

void xiaotai_mem_failure(xiaotai_mem_failure_t *out)
{
    /* Counting only these wrappers would miss failures inside the system
     * libraries. Linux supplies no process-wide failure observer here. */
    if (out) *out = (xiaotai_mem_failure_t){.error = XIAOTAI_ERR_NOT_SUPPORTED};
}

xiaotai_err_t xiaotai_mem_trace_start(void) { return XIAOTAI_ERR_NOT_SUPPORTED; }
xiaotai_err_t xiaotai_mem_trace_stop(void) { return XIAOTAI_ERR_NOT_SUPPORTED; }
xiaotai_err_t xiaotai_mem_trace_dump(xiaotai_port_write_fn_t write, void *ctx)
{
    (void)write;
    (void)ctx;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
