// SPDX-License-Identifier: MIT
#pragma once
/* Layer-1 external console command parser for AT+ROOM / AT+CALL (FIND/DIAL/
 * VIDEO/ANSWER/REJECT/HANGUP) / AT+BIND / AT+AI / AT+VIEW. Depends ONLY on
 * common/framework/include/xiaotai/ui_contract.h and standard C headers.
 * Every state-changing request goes through xiaotai_ui_post_external(). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/framework.h"
#include "xiaotai/live_assembly.h"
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

/* Registers the 5 business AT commands on the framework command registry. */
xiaotai_err_t xiaotai_live_commands_register(void);

/* L1 production console application descriptor provider (live_assembly.h). */
xiaotai_err_t xiaotai_live_console_app(xiaotai_application_t *out);

/* Stops and resets the AT console engine state owned by live_console. */
void xiaotai_live_console_reset(void);

/* Returns whether the interactive AT engine initialized cleanly; optionally reports last error. */
bool xiaotai_live_console_at_ready(xiaotai_err_t *out_err);

#ifdef __cplusplus
}
#endif
