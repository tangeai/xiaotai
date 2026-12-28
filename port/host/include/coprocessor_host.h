// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/err.h"
#include <stdint.h>

/* Task-serialized fixture. Install before discovery. Update the borrowed
 * sample between calls to simulate a changing remote device. NULL removes it. */
typedef struct {
    uint32_t chip_id, ready_after_ms;
    xiaotai_err_t read_error;
    char project[32], version[32], platform[32], protocol[32];
    uint8_t elf_sha256[32];
} host_coprocessor_t;

void host_coprocessor_install(const host_coprocessor_t *sample);
