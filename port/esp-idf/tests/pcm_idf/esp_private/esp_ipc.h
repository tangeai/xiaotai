// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
extern unsigned caller_cpu;
#define xPortGetCoreID() caller_cpu
int esp_ipc_call_nonblocking(uint32_t cpu, void (*callback)(void *), void *arg);
