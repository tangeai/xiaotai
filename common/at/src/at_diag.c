// SPDX-License-Identifier: MIT
/* Read-only field diagnostics console (xiaotai/at_diag.h). Self-contained:
 * it shares the vocabulary of the full console engine but none of its
 * state, tasks or buffers, so a product opens it without the engine. */
#include "xiaotai/at_diag.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai/port/mem.h"
#include "xiaotai/port/sys.h"

struct xiaotai_at_diag_out {
    unsigned withheld; /* a line held back for its content */
    unsigned overlong; /* a line too long to show whole */
};

typedef struct {
    char name[XIAOTAI_AT_DIAG_STAGE_NAME];
    size_t lowest;
} stage_t;

static struct {
    bool configured;
    xiaotai_at_diag_config_t config;
    char line[XIAOTAI_AT_DIAG_LINE_MAX];
    size_t length;
    bool too_long, bad;
    stage_t stages[XIAOTAI_AT_DIAG_STAGES];
    size_t stage_count;
    xiaotai_at_diag_stats_t stats;
} s;

static char upper(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c; }
static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }
static bool digit(char c) { return c >= '0' && c <= '9'; }

static void emit(const char *line)
{
    s.config.write(s.config.write_ctx, line, strlen(line));
}

/* Four dot-separated groups of 1..3 digits, not inside a longer number. */
static bool has_address(const char *text)
{
    for (size_t i = 0; text[i]; ++i) {
        if (!digit(text[i]) || (i && (digit(text[i - 1]) || text[i - 1] == '.'))) continue;
        size_t at = i;
        unsigned groups = 0;
        for (;;) {
            size_t n = 0;
            while (digit(text[at + n])) ++n;
            if (!n || n > 3) break;
            at += n;
            if (++groups == 4) {
                if (text[at] != '.' && !digit(text[at])) return true;
                break;
            }
            if (text[at] != '.') break;
            ++at;
        }
    }
    return false;
}

static bool contains_word(const char *text, const char *word)
{
    const size_t n = strlen(word);
    for (size_t i = 0; text[i]; ++i) {
        size_t k = 0;
        while (k < n && text[i + k] && lower(text[i + k]) == word[k]) ++k;
        if (k == n) return true;
    }
    return false;
}

static bool secret_like(const char *line)
{
    return has_address(line) || contains_word(line, "ssid") || contains_word(line, "password") ||
           contains_word(line, "psk") || contains_word(line, "key=");
}

void xiaotai_at_diag_printf(xiaotai_at_diag_out_t *out, const char *format, ...)
{
    if (!out || !format || !s.configured) return;
    char line[XIAOTAI_AT_DIAG_OUT_MAX + 2];
    va_list args;
    va_start(args, format);
    const int length = vsnprintf(line, sizeof line, format, args);
    va_end(args);
    if (length < 0 || (size_t)length > XIAOTAI_AT_DIAG_OUT_MAX || memchr(line, '\n', (size_t)length) ||
        memchr(line, '\r', (size_t)length)) {
        ++out->overlong;
        ++s.stats.withheld;
        return;
    }
    if (secret_like(line)) {
        ++out->withheld;
        ++s.stats.withheld;
        return;
    }
    emit(line);
}

/* A printable token: "-" for none, '_' for a space or control character. */
static void token(char *out, size_t capacity, const char *value, size_t limit)
{
    size_t n = 0;
    for (; value && value[n] && n < limit && n + 1 < capacity; ++n) {
        const unsigned char c = (unsigned char)value[n];
        out[n] = c > ' ' && c < 127 ? (char)c : '_';
    }
    if (!n) out[n++] = '-';
    out[n] = '\0';
}

static void version(xiaotai_at_diag_out_t *out)
{
    xiaotai_firmware_t firmware;
    memset(&firmware, 0, sizeof firmware);
    xiaotai_firmware(&firmware);
    char ver[40], board[40], rev[24], chip[24], elf[17];
    token(ver, sizeof ver, s.config.version && *s.config.version ? s.config.version : firmware.version, 39);
    token(board, sizeof board, s.config.board, 39);
    token(rev, sizeof rev, s.config.hw_rev, 23);
    token(chip, sizeof chip, firmware.chip, 23);
    token(elf, sizeof elf, firmware.elf_sha256, 16);
    xiaotai_at_diag_printf(out, "+VERSION: version=%s build=%" PRIu32 " board=%s hw_rev=%s chip=%s elf=%s", ver,
                           s.config.build, board, rev, chip, elf);
}

static void mem(xiaotai_at_diag_out_t *out)
{
    xiaotai_mem_stats_t internal, bulk;
    xiaotai_mem_stats(XIAOTAI_MEM_INTERNAL, &internal);
    xiaotai_mem_stats(XIAOTAI_MEM_BULK, &bulk);
    xiaotai_mem_failure_t failure;
    memset(&failure, 0, sizeof failure);
    xiaotai_mem_failure(&failure);
    const bool psram = xiaotai_mem_has_external();
    xiaotai_at_diag_printf(out,
                           "+MEM: internal_free=%zu internal_largest=%zu internal_min=%zu psram=%d psram_free=%zu "
                           "psram_min=%zu failures=%" PRIu32,
                           internal.free, internal.largest_block, internal.minimum_free, psram ? 1 : 0,
                           psram ? bulk.free : (size_t)0, psram ? bulk.minimum_free : (size_t)0, failure.failures);
    const stage_t *low = NULL;
    for (size_t i = 0; i < s.stage_count; ++i) {
        xiaotai_at_diag_printf(out, "+MEM-STAGE: stage=%s lowest=%zu", s.stages[i].name, s.stages[i].lowest);
        if (!low || s.stages[i].lowest < low->lowest) low = &s.stages[i];
    }
    if (low)
        xiaotai_at_diag_printf(out, "+MEM-LOW: stages=%zu lowest=%zu stage=%s", s.stage_count, low->lowest, low->name);
    else
        xiaotai_at_diag_printf(out, "+MEM-LOW: stages=0 lowest=- stage=-");
}

static void help(xiaotai_at_diag_out_t *out)
{
    static const char *const names[] = {"AT", "AT+HELP", "AT+VERSION", "AT+STATUS", "AT+MEM", "AT+HAL"};
    for (size_t i = 0; i < sizeof names / sizeof *names; ++i) xiaotai_at_diag_printf(out, "+HELP: %s", names[i]);
}

static void finish(bool ok, const char *error)
{
    if (ok) {
        ++s.stats.ok;
        emit("OK");
    } else {
        ++s.stats.errors;
        emit(error);
    }
}

static void run(char *line)
{
    ++s.stats.lines;
    size_t n = strlen(line);
    while (n && line[n - 1] == ' ') line[--n] = '\0';
    char *word = line;
    while (*word == ' ') ++word;
    char *rest = word;
    while (*rest && *rest != ' ') {
        *rest = upper(*rest);
        ++rest;
    }
    const bool has_args = *rest != '\0';
    *rest = '\0';

    static const struct {
        const char *name;
        int kind;
    } commands[] = {{"AT", 0}, {"AT+HELP", 1}, {"AT+VERSION", 2}, {"AT+STATUS", 3}, {"AT+MEM", 4}, {"AT+HAL", 5}};
    int kind = -1;
    for (size_t i = 0; i < sizeof commands / sizeof *commands; ++i) {
        if (!strcmp(word, commands[i].name)) kind = commands[i].kind;
    }
    if (kind < 0) {
        finish(false, "ERROR: NOT_FOUND COMMAND");
        return;
    }
    if (has_args) {
        finish(false, "ERROR: INVALID_ARG ARGUMENTS");
        return;
    }
    xiaotai_at_diag_source_fn source = kind == 3 ? s.config.status : kind == 5 ? s.config.hal : NULL;
    if ((kind == 3 || kind == 5) && !source) {
        finish(false, "ERROR: NOT_SUPPORTED NO_SOURCE");
        return;
    }
    xiaotai_at_diag_out_t out = {0};
    switch (kind) {
    case 1: help(&out); break;
    case 2: version(&out); break;
    case 4: mem(&out); break;
    case 3:
    case 5: source(&out, s.config.source_ctx); break;
    default: break;
    }
    if (out.withheld)
        finish(false, "ERROR: FAIL WITHHELD");
    else if (out.overlong)
        finish(false, "ERROR: FAIL OUTPUT");
    else
        finish(true, NULL);
}

static void end_line(void)
{
    if (s.too_long) {
        ++s.stats.lines;
        ++s.stats.too_long;
        finish(false, "ERROR: INVALID_SIZE LINE_TOO_LONG");
    } else if (s.bad) {
        ++s.stats.lines;
        ++s.stats.bad;
        finish(false, "ERROR: INVALID_ARG BAD_CHARACTER");
    } else {
        s.line[s.length] = '\0';
        size_t first = 0;
        while (s.line[first] == ' ') ++first;
        if (s.line[first]) run(s.line + first);
    }
    s.length = 0;
    s.too_long = s.bad = false;
}

void xiaotai_at_diag_feed(const char *data, size_t size)
{
    if (!s.configured || !data) return;
    for (size_t i = 0; i < size; ++i) {
        char c = data[i];
        if (c == '\r' || c == '\n') {
            /* CR LF ends one line: the LF after a CR finds nothing pending. */
            if (s.length || s.too_long || s.bad) end_line();
            continue;
        }
        if (c == 8 || c == 127) {
            if (s.length && !s.too_long) --s.length;
            continue;
        }
        if (c == '\t') c = ' ';
        const unsigned char u = (unsigned char)c;
        if (u < 0x20 || u > 0x7e) {
            s.bad = true;
            continue;
        }
        if (s.length + 1 < sizeof s.line)
            s.line[s.length++] = c;
        else
            s.too_long = true;
    }
}

void xiaotai_at_diag_line(const char *line)
{
    if (!line) return;
    xiaotai_at_diag_feed(line, strlen(line));
    xiaotai_at_diag_feed("\n", 1);
}

xiaotai_err_t xiaotai_at_diag_configure(const xiaotai_at_diag_config_t *config)
{
    if (!config || !config->write) return XIAOTAI_ERR_INVALID_ARG;
    s.config = *config;
    s.length = 0;
    s.too_long = s.bad = false;
    s.configured = true;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_at_diag_mem_stage(const char *stage, size_t lowest)
{
    if (!stage || !*stage) return XIAOTAI_ERR_INVALID_ARG;
    char name[XIAOTAI_AT_DIAG_STAGE_NAME];
    token(name, sizeof name, stage, XIAOTAI_AT_DIAG_STAGE_NAME - 1);
    for (size_t i = 0; i < s.stage_count; ++i) {
        if (!strcmp(s.stages[i].name, name)) {
            if (lowest < s.stages[i].lowest) s.stages[i].lowest = lowest;
            return XIAOTAI_OK;
        }
    }
    if (s.stage_count == XIAOTAI_AT_DIAG_STAGES) return XIAOTAI_ERR_NO_MEM;
    memcpy(s.stages[s.stage_count].name, name, sizeof name);
    s.stages[s.stage_count++].lowest = lowest;
    return XIAOTAI_OK;
}

void xiaotai_at_diag_stats(xiaotai_at_diag_stats_t *stats)
{
    if (stats) *stats = s.stats;
}

void xiaotai_at_diag_reset(void) { memset(&s, 0, sizeof s); }
