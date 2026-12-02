#pragma once
#include <stdbool.h>
#include <stdint.h>

#define XIAOTAI_OTA_INTERVAL_MS (6U * 60U * 60U * 1000U)

typedef struct {
    bool started;
    uint32_t last_attempt_ms;
} xiaotai_ota_interval_t;

/* Called by the session owner, including when the previous submission failed. */
static inline bool xiaotai_ota_check_due(xiaotai_ota_interval_t *interval, uint32_t now)
{
    if (interval->started && (uint32_t)(now - interval->last_attempt_ms) < XIAOTAI_OTA_INTERVAL_MS)
        return false;
    interval->last_attempt_ms = now;
    interval->started = true;
    return true;
}
