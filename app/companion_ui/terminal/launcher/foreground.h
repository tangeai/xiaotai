// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    bool interactive;
    bool (*quit)(void);
    int (*listen)(int (*command)(const char *, int32_t, char *, size_t));
    void (*disconnect)(void);
    void (*station_tick)(bool online, bool active);
} xt_foreground_t;

int xt_live_foreground(const void *context, void (*tick)(void));
