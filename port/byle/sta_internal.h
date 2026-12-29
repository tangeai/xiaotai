// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/err.h"
#include <stddef.h>
#include <stdint.h>

enum { BYLE_STA_MAX_FRAME = 7 + 32 + 1 + 64 + 1 };
enum { BYLE_STA_IDLE, BYLE_STA_SENDING, BYLE_STA_PENDING, BYLE_STA_LINK_INDICATED };

/* One serialized task owner. Zero-initialize once. Reset ends an attempt but
 * never recycles its generation. No SSID, DHCP or persistence proof here. */
typedef struct {
    uint32_t generation;
    uint8_t phase;
    uint8_t scratch[BYLE_STA_MAX_FRAME];
} byle_sta_t;

/* Optional synchronous, all-or-nothing copy. Never retain the frame pointer.
 * Report the exact copied size, discard partial work on error and scrub any
 * owned copies after use. A void SDK send cannot satisfy this contract. */
typedef xiaotai_err_t (*byle_sta_enqueue_t)(void *ctx, uint32_t generation,
                                           const uint8_t *frame, size_t size, size_t *copied);

/* Borrow non-aliasing, counted input spans. The caller wipes its own input.
 * OK means only that the transport accepted the entire configuration frame. */
xiaotai_err_t byle_sta_submit(byle_sta_t *sta, byle_sta_enqueue_t enqueue, void *ctx,
                              const uint8_t *ssid, size_t ssid_size,
                              const uint8_t *password, size_t password_size);
xiaotai_err_t byle_sta_check_config(const uint8_t *frame, size_t size);

/* The owner must supply the generation captured at the source. Drop ambiguous
 * events. Never tag an uncorrelated SDK notification with the current ID.
 * Only a single status byte is supported. No address or network capability. */
xiaotai_err_t byle_sta_status(byle_sta_t *sta, uint32_t generation,
                              const uint8_t *frame, size_t size);
xiaotai_err_t byle_sta_reset(byle_sta_t *sta, uint32_t generation);
