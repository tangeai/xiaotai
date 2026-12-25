// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One complete local request. Returns response length, excluding newline. */
int xt_console_request(const char *command,long pid,char *reply,size_t capacity);

#ifdef __cplusplus
}
#endif
