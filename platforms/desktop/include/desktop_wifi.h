#pragma once
#include <stdbool.h>

/* One temporary, user-confirmed association. No credential in the app profile. */
bool desktop_wifi_join(const char *ssid, const char *password);
bool desktop_wifi_clear(void);

typedef struct {
    char ssid[64], mac[24], ip[48], signal[24];
} desktop_link_t;
void desktop_link_read(desktop_link_t *link);
