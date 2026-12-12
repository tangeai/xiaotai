#pragma once
#include <stdbool.h>

/* One temporary, user-confirmed association. No credential in the app profile. */
bool desktop_wifi_join(const char *ssid, const char *password);
bool desktop_wifi_clear(void);
