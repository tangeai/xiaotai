#pragma once
#include <stdbool.h>
#include <stdint.h>

#define XIAOTAI_OTA_INTERVAL_MS (6U * 60U * 60U * 1000U)
#define XIAOTAI_OTA_NOTIFICATION_RETRY_MS 1000U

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

typedef struct {
    bool pending;
    bool retry_armed;
    uint32_t last_attempt_ms;
} xiaotai_ota_notification_t;

/* The runtime owns the pending notification. A successful submission
 * consumes it, and repeated notifications share the same retry window. */
static inline void xiaotai_ota_notification_service(xiaotai_ota_notification_t *notice,
                                                     bool idle, uint32_t now,
                                                     int (*submit)(void))
{
    if (!notice->pending || !idle) return;
    if (notice->retry_armed &&
        (uint32_t)(now - notice->last_attempt_ms) < XIAOTAI_OTA_NOTIFICATION_RETRY_MS)
        return;
    if (submit() == 0) {
        *notice = (xiaotai_ota_notification_t){0};
        return;
    }
    notice->retry_armed = true;
    notice->last_attempt_ms = now;
}
