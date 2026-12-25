// SPDX-License-Identifier: MIT
#pragma once

#include "clock_internal.h"

/* The network task publishes a distinct nonzero generation after Wi-Fi
 * TCP/IP init, address and DNS setup. Publish zero before losing the link.
 * Repeating the current generation preserves the active batch. */
void byle_clock_dns_link(uint32_t generation);

typedef enum {
    BYLE_DNS_FAILED,
    BYLE_DNS_PENDING,
    BYLE_DNS_READY,
} byle_dns_state_t;

/* One concurrent batch. Zero means no work was accepted. The caller owns
 * the absolute monotonic deadline and must finish on every exit path. */
uint32_t byle_clock_dns_begin(const clock_servers_t *servers, int64_t deadline_us);
/* Only READY writes a network-order IPv4 address. */
byle_dns_state_t byle_clock_dns_read(uint32_t batch, size_t index, uint32_t *ipv4);
/* Retire the batch. False if it was cancelled, including by a link change. */
bool byle_clock_dns_finish(uint32_t batch);
