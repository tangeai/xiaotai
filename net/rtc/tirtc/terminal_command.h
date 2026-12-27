// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>

/* The request identifier is 15 bits. The low bit marks a response and
 * the upper half carries the original sequence in both directions. */
enum { XT_RTC_RESPONSE_BIT = 1u };

static inline uint32_t xt_rtc_command_word(uint16_t id, uint16_t sequence)
{
    return ((uint32_t)sequence << 16) | ((id & 0x7fffu) << 1);
}

static inline uint16_t xt_rtc_command_id(uint32_t word)
{
    return (uint16_t)((word >> 1) & 0x7fffu);
}

static inline uint16_t xt_rtc_sequence(uint32_t word)
{
    return (uint16_t)(word >> 16);
}
