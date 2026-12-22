// SPDX-License-Identifier: MIT
#pragma once
/* Layer-1 external console command parser for AT+ROOM / AT+CALL (FIND/DIAL/
 * VIDEO/ANSWER/REJECT/HANGUP) / AT+BIND / AT+AI / AT+VIEW. Depends ONLY on
 * common/framework/include/xiaotai/ui_contract.h and standard C headers.
 * Every state-changing request goes through xiaotai_ui_post_external(). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/ui_contract.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*xiaotai_live_commands_write_fn)(const char *line, void *ctx);

/* Parses and executes one AT line. Returns true if recognized and answered. */
bool xiaotai_live_commands_run(const char *line, xiaotai_live_commands_write_fn write, void *ctx);

/* Same as above, additionally reporting the action/query result in *out_err. */
bool xiaotai_live_commands_exec(const char *line, xiaotai_live_commands_write_fn write, void *ctx,
                                xiaotai_err_t *out_err);

#ifdef __cplusplus
}
#endif
