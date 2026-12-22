#ifndef XIAOTAI_NETWORK_H
#define XIAOTAI_NETWORK_H

#include <stdbool.h>
#include <stddef.h>

int xiaotai_network_start(void);
int xiaotai_network_submit_wifi(const unsigned char *data, unsigned length);
void xiaotai_network_ble_rx(const unsigned char *data, unsigned length);
void xiaotai_network_ble_reset(void);

/* 0xB006 notification on A042. Enable notifications before writing A040. */
enum {
    XIAOTAI_CLEAR_OK = 0,
    XIAOTAI_CLEAR_BUSY = 1,
    XIAOTAI_CLEAR_WRITE_FAILED = 2,
    XIAOTAI_CLEAR_VERIFY_FAILED = 3
};
bool xiaotai_network_ble_clear_pending(void);
int xiaotai_network_ble_clear_reply(unsigned char status);
bool xiaotai_network_ready(void);
bool xiaotai_network_provisioning(void);
int xiaotai_network_get_ip(char *address, size_t capacity);
/** Retain saved credentials, disconnect STA, and open the AP portal. */
int xiaotai_network_enter_provisioning(void);

#endif
