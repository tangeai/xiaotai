// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One complete local request. Returns response length, excluding newline. */
int xt_console_request(const char *command,int32_t pid,char *reply,size_t capacity);

#ifdef __cplusplus
}
#endif
