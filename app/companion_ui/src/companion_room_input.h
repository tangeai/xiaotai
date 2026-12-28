// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/ui_contract.h"
#include <stdbool.h>
#include <stddef.h>

/* Landscape intents encode the field in the high bits and a one-based
 * keypad position in the low nibble. LVGL uses the same positions. */
typedef enum { ROOM_NUMBER, ROOM_SECRET, ROOM_NEW_SECRET } companion_room_input_t;
enum { ROOM_KEY_DELETE = 10, ROOM_KEY_ZERO, ROOM_KEY_SUBMIT, ROOM_KEY_COUNT = ROOM_KEY_SUBMIT };

static const char *const companion_room_keys[ROOM_KEY_COUNT] = {
    "1", "2", "3", "4", "5", "6", "7", "8", "9", "删除", "0", "确定"
};

static inline char companion_room_digit(int key)
{
    if (key == ROOM_KEY_ZERO) return '0';
    return key >= 1 && key <= 9 ? (char)('0' + key) : 0;
}

/* Joining an open room is the only form step that accepts empty input.
 * Adapters check the character set via text validation or widget filters. */
static inline bool companion_room_length_ok(companion_room_input_t field, size_t length)
{
    if (field == ROOM_NUMBER) return length == XIAOTAI_UI_ROOM_CODE_DIGITS;
    return length == XIAOTAI_UI_ROOM_PASSWORD_DIGITS || (field == ROOM_SECRET && !length);
}
