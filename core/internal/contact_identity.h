// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/ui_contract.h"

typedef struct {
    uint64_t value;
    uint32_t epoch;
    uint32_t tag;
} contact_id_t;
_Static_assert(sizeof(contact_id_t) == sizeof(xiaotai_ui_contact_id_t), "local ID layout");

/* Synchronous view of one channel. The owner keeps the book locked and
 * owns both keys. Neither the keys nor the row strings may be retained. */
typedef struct {
    const uint64_t *salt;
    const uint64_t *format_key;
    uint32_t epoch;
    uint16_t count;
    uint8_t channel;
    bool complete;
    const char *(*row)(uint8_t channel, uint16_t index);
} contact_rows_t;

xiaotai_err_t contact_encode(contact_rows_t rows, uint16_t index, xiaotai_ui_contact_id_t *out);
xiaotai_err_t contact_find(contact_rows_t rows, const contact_id_t *id, uint16_t *out);
bool live_normalize_contact_name(const char *src, char *dst, size_t cap);
