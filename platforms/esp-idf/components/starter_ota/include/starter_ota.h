#pragma once
#include <stdbool.h>
#include <stdint.h>

void starter_ota_offer(const char *response, const char *version, uint32_t build);
void starter_ota_profile_accepted(void);
/* Called only by the session owner. During boot selection hold new media intents. */
bool starter_ota_service(bool idle, bool events_waiting);
bool starter_ota_reboot_notice(void);
const char *starter_ota_status(void);
