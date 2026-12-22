/* BR28 exposes resource counters, but no task peak or CPU sampling API here. */
#include "xiaotai_metrics.h"

#include "byle_osal.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

static atomic_uint s_state_generation;
static atomic_int s_rssi = -128;
static atomic_uint s_connects;
static atomic_uint s_disconnects;
static char s_state[24];

void xiaotai_metrics_snapshot(xiaotai_metrics_snapshot_t *out)
{
    if (out == NULL) return;
    memset(out, 0, sizeof(*out));
    out->sampled = false;
    (void)snprintf(out->state, sizeof(out->state), "%s", s_state);
}

void xiaotai_metrics_copy_events(char *out, size_t capacity)
{
    if (out == NULL || capacity == 0U) return;
    (void)snprintf(out, capacity, "暂无事件");
}

int xiaotai_metrics_start(void)
{
    byle_log_runtime_memory("boot_metrics");
    return 0;
}

void xiaotai_metrics_set_state(const char *state)
{
    if (state == NULL) return;
    (void)snprintf(s_state, sizeof(s_state), "%s", state);
    atomic_fetch_add(&s_state_generation, 1U);
}

void xiaotai_metrics_network_event(bool connected)
{
    if (connected) {
        atomic_fetch_add(&s_connects, 1U);
    } else {
        atomic_store(&s_rssi, -128);
        atomic_fetch_add(&s_disconnects, 1U);
    }
}

int xiaotai_metrics_cached_rssi(void)
{
    return atomic_load(&s_rssi);
}
