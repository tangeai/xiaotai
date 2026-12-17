// SPDX-License-Identifier: MIT
/* What an application installed by the board's own system (Vibe Mode) must do
 * at boot on ESP32-S31 Mosaico: power the BBPLL up when a newer bootloader left
 * it down (a constructor, before app_main), and confirm the OTA image once it
 * has run well for a while, so the board's system does not roll it back. */
#ifndef MOSAICO_BOOT_CONTRACT_H
#define MOSAICO_BOOT_CONTRACT_H

#include <stdbool.h>

#include "xiaotai/port/err.h"

/* How long the image must run before it is confirmed. */
#define BOOT_CONTRACT_CONFIRM_AFTER_MS 10000U

/* True when the constructor found the BBPLL down and powered it up. */
bool boot_contract_bbpll_restored(void);

/* Prints the BBPLL result and the OTA state of the running image; when it runs
 * from an OTA slot and waits for confirmation, starts a task that confirms it
 * after BOOT_CONTRACT_CONFIRM_AFTER_MS. Anything else confirms nothing. */
xiaotai_err_t boot_contract_start(void);

#endif /* MOSAICO_BOOT_CONTRACT_H */
