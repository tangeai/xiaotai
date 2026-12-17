// SPDX-License-Identifier: MIT
#pragma once
/* Read-only field diagnostics console: four questions a technician asks a
 * device over its serial line, answered in the AT vocabulary of
 * xiaotai/at_command.h (data lines "+NAME: key=value ...", then one final
 * line "OK" or "ERROR: <code> <reason>"), and nothing else. It changes no
 * state, reads no setting and runs no command of the full console engine
 * (xiaotai/at.h), so it can stay open on a delivered device:
 *
 *   AT            OK
 *   AT+HELP       +HELP: <command>, one line each
 *   AT+VERSION    +VERSION: version= build= board= hw_rev= chip= elf=
 *                 (elf: the first 16 hex digits of the ELF's SHA-256, "-"
 *                 where the platform has none)
 *   AT+STATUS     the lines of the status source (link, call and AI chat
 *                 activity and generation, contacts)
 *   AT+MEM        +MEM: internal_free= internal_largest= internal_min=
 *                 psram= psram_free= psram_min= failures=, then one
 *                 +MEM-STAGE: stage= lowest= per stage the product marked
 *                 (xiaotai_at_diag_mem_stage) and +MEM-LOW: stages= lowest=
 *                 stage= (the lowest of them, "-" before the first)
 *   AT+HAL        the lines of the hardware source (needs, present and
 *                 missing masks, the parts that are ready)
 *
 * Errors: a line that does not start with "AT" or names another command is
 * "ERROR: NOT_FOUND COMMAND"; arguments after a command are "ERROR:
 * INVALID_ARG ARGUMENTS"; AT+STATUS or AT+HAL without a source are "ERROR:
 * NOT_SUPPORTED NO_SOURCE". The command word is matched without regard to
 * case.
 *
 * Line input as the full engine takes it: CR, LF or CR LF end a line, an empty
 * line is ignored, backspace (8) and delete (127) remove the last character,
 * a tab is a space, leading and trailing spaces are dropped. A byte outside
 * 0x20..0x7E spoils the line ("ERROR: INVALID_ARG BAD_CHARACTER" at its end,
 * nothing runs); a line longer than XIAOTAI_AT_DIAG_LINE_MAX - 1 characters is
 * kept no further and answered "ERROR: INVALID_SIZE LINE_TOO_LONG" at its end,
 * so no input overflows anything and the next line is read as usual.
 *
 * Output never carries a network secret: no source line may contain an IPv4
 * address (four dot-separated groups of digits) or the words ssid, password,
 * psk or key= (any case). Such a line is withheld and the command ends with
 * "ERROR: FAIL WITHHELD"; a line longer than XIAOTAI_AT_DIAG_OUT_MAX
 * characters is withheld as "ERROR: FAIL OUTPUT". The sources of this tree
 * print counts, states and masks only.
 *
 * Tasks: configure, the stage marks and the input calls come from one task
 * (the product's main task or the sample's input loop); the sources run on
 * it and must only read state that any task may read. Plain C11 on the port
 * headers; the same source runs in the samples and on the boards. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_AT_DIAG_LINE_MAX 64U   /* input line with its terminator */
#define XIAOTAI_AT_DIAG_OUT_MAX 160U   /* characters of one output line */
#define XIAOTAI_AT_DIAG_STAGES 16U     /* stages AT+MEM keeps */
#define XIAOTAI_AT_DIAG_STAGE_NAME 24U /* stage name with its terminator */

/* Where a source writes its lines (xiaotai_at_diag_printf). */
typedef struct xiaotai_at_diag_out xiaotai_at_diag_out_t;

/* One output line without its line end, terminated; length excludes the
 * terminator. The transport adds the line end (CR LF on a serial line). */
typedef void (*xiaotai_at_diag_write_fn)(void *ctx, const char *line, size_t length);

/* A source of AT+STATUS or AT+HAL lines. */
typedef void (*xiaotai_at_diag_source_fn)(xiaotai_at_diag_out_t *out, void *ctx);

typedef struct {
    /* Static strings; NULL or "" are shown as "-". Characters outside
     * 0x21..0x7E are shown as '_'. */
    const char *version;
    uint32_t build;
    const char *board;
    const char *hw_rev;
    /* NULL: the command answers NOT_SUPPORTED NO_SOURCE. */
    xiaotai_at_diag_source_fn status;
    xiaotai_at_diag_source_fn hal;
    void *source_ctx;
    /* Required. */
    xiaotai_at_diag_write_fn write;
    void *write_ctx;
} xiaotai_at_diag_config_t;

/* Copies config (not the strings). XIAOTAI_ERR_INVALID_ARG without config or
 * write. A later call replaces the configuration; input not yet ended is
 * dropped. */
xiaotai_err_t xiaotai_at_diag_configure(const xiaotai_at_diag_config_t *config);

/* Bytes as they arrive from the transport, in any pieces; each line they end
 * runs. Nothing happens before configure. */
void xiaotai_at_diag_feed(const char *data, size_t size);

/* One complete line without its line end, as a sample's input loop has it:
 * the same as feeding it followed by LF. */
void xiaotai_at_diag_line(const char *line);

/* [source] One output line, formatted as printf. */
void xiaotai_at_diag_printf(xiaotai_at_diag_out_t *out, const char *format, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

/* Records the lowest internal free RAM of one boot stage for AT+MEM. A stage
 * marked again keeps the lower value; past XIAOTAI_AT_DIAG_STAGES names
 * XIAOTAI_ERR_NO_MEM. The name is cut to XIAOTAI_AT_DIAG_STAGE_NAME - 1
 * characters, spaces shown as '_'. XIAOTAI_ERR_INVALID_ARG for an empty name. */
xiaotai_err_t xiaotai_at_diag_mem_stage(const char *stage, size_t lowest);

typedef struct {
    uint32_t lines;      /* lines run, the refused ones included */
    uint32_t ok;
    uint32_t errors;
    uint32_t too_long;   /* LINE_TOO_LONG */
    uint32_t bad;        /* BAD_CHARACTER */
    uint32_t withheld;   /* output lines held back */
} xiaotai_at_diag_stats_t;

void xiaotai_at_diag_stats(xiaotai_at_diag_stats_t *stats);

/* Tests: forgets the configuration, the stages, the input and the counters. */
void xiaotai_at_diag_reset(void);

#ifdef __cplusplus
}
#endif
