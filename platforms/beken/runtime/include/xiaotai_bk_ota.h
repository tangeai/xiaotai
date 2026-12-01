#pragma once
#include <stdbool.h>

/* The platform worker owns the download, the control task grants installation. */
void xiaotai_bk_ota_offer(const char *response);
bool xiaotai_bk_ota_service(bool idle, bool queue_empty);
const char *xiaotai_bk_ota_status(void);
