#include "ota.h"
#include "starter_ota.h"
#include "esp_app_desc.h"
#include <stdio.h>
#include <string.h>

void ota_get_snapshot(ota_snapshot_t *out)
{
    if (!out) return;
    *out = (ota_snapshot_t){0};
    const char *status = starter_ota_status();
    snprintf(out->message, sizeof(out->message), "%s", status);
    snprintf(out->current_version, sizeof(out->current_version), "%s", esp_app_get_description()->version);
    out->running = strcmp(status, "downloading") == 0 || starter_ota_reboot_notice();
    if (out->running) out->state = OTA_STATE_DOWNLOADING;
    else if (strcmp(status, "failed") == 0) out->state = OTA_STATE_FAILED;
}
