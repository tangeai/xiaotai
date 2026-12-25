// SPDX-License-Identifier: MIT
/* The read-only field diagnostics console: each command's output contract,
 * the safe errors (unknown command, arguments, no source, a spoiled or
 * over-long line, input in pieces) and the guard that keeps network secrets
 * off the line. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xiaotai/at_diag.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/sys.h"

static int s_failures;
#define CHECK(c)                                                                     \
    do {                                                                             \
        if (!(c)) {                                                                  \
            fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c);   \
            ++s_failures;                                                            \
        }                                                                            \
    } while (0)

static char s_out[8192];
static unsigned s_lines;

static void sink(void *ctx, const char *line, size_t length)
{
    CHECK(ctx == (void *)&s_lines);
    CHECK(strlen(line) == length);
    CHECK(length <= XIAOTAI_AT_DIAG_OUT_MAX);
    if (strlen(s_out) + length + 2 < sizeof s_out) {
        strcat(s_out, line);
        strcat(s_out, "|");
    }
    ++s_lines;
}

static const char *run(const char *line)
{
    s_out[0] = '\0';
    s_lines = 0;
    xiaotai_at_diag_line(line);
    return s_out;
}

static bool firmware_known = true;

void __wrap_xiaotai_firmware(xiaotai_firmware_t *firmware)
{
    *firmware = (xiaotai_firmware_t){0};
    if (!firmware_known) return;
    *firmware = (xiaotai_firmware_t){.version = "3.0.0-dev", .platform = "ESP-IDF", .chip = "esp32p4", .cores = 2,
        .elf_sha256 = "99a77cc48696caa7668845ab46d4883a680ee7dadac931cc8f2c52a93f1743e4"};
}

void __wrap_xiaotai_mem_failure(xiaotai_mem_failure_t *failure)
{
    memset(failure, 0, sizeof *failure);
    failure->installed = true;
    failure->failures = 2;
}

static int s_mode;

static void status(xiaotai_at_diag_out_t *out, void *ctx)
{
    CHECK(ctx == (void *)&s_mode);
    switch (s_mode) {
    case 0:
        xiaotai_at_diag_printf(out, "+STATUS: net=up call=idle call_gen=%u contacts=%u", 6U, 4U);
        break;
    case 1: /* an address must never reach the line */
        xiaotai_at_diag_printf(out, "+STATUS: net=up");
        xiaotai_at_diag_printf(out, "+NET: at=%d.%d.%d.%d", 10, 1, 2, 3);
        break;
    case 2:
        xiaotai_at_diag_printf(out, "+NET: SSID=%s", "home");
        break;
    case 3:
        xiaotai_at_diag_printf(out, "+NET: wifi_password_hex=%s", "41");
        break;
    case 4: {
        char wide[XIAOTAI_AT_DIAG_OUT_MAX + 8];
        memset(wide, 'x', sizeof wide - 1);
        wide[sizeof wide - 1] = '\0';
        xiaotai_at_diag_printf(out, "+STATUS: %s", wide);
        break;
    }
    case 5: /* versions, longer dotted runs and a mask are not addresses */
        xiaotai_at_diag_printf(out, "+STATUS: v=3.0.0 t=1.2.3.4.5 n=12345.6.7.8 mask=0x0000003f");
        break;
    case 6:
        xiaotai_at_diag_printf(out, "+STATUS: psk_less=0");
        break;
    default:
        break;
    }
}

static void hal(xiaotai_at_diag_out_t *out, void *ctx)
{
    (void)ctx;
    xiaotai_at_diag_printf(out, "+HAL: needs=0x%08x present=0x%08x missing=0x%08x", 0x3fU, 0x7fU, 0U);
    xiaotai_at_diag_printf(out, "+HAL-READY: count=2 parts=display,key");
}

static xiaotai_at_diag_config_t config(void)
{
    return (xiaotai_at_diag_config_t){.version = "3.0.0-dev",
                                      .build = 0,
                                      .board = "waveshare-esp32-p4-wifi6-touch-lcd-3-5",
                                      .hw_rev = "rev3",
                                      .status = status,
                                      .hal = hal,
                                      .source_ctx = &s_mode,
                                      .write = sink,
                                      .write_ctx = &s_lines};
}

int main(void)
{
    /* Nothing runs before configure; configure needs a writer. */
    xiaotai_at_diag_line("AT");
    CHECK(s_lines == 0);
    CHECK(xiaotai_at_diag_configure(NULL) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_at_diag_config_t c = config();
    c.write = NULL;
    CHECK(xiaotai_at_diag_configure(&c) == XIAOTAI_ERR_INVALID_ARG);
    c = config();
    CHECK(xiaotai_at_diag_configure(&c) == XIAOTAI_OK);

    CHECK(!strcmp(run("AT"), "OK|"));
    CHECK(!strcmp(run("  at  "), "OK|"));
    CHECK(!strcmp(run("AT+HELP"),
                  "+HELP: AT|+HELP: AT+HELP|+HELP: AT+VERSION|+HELP: AT+STATUS|+HELP: AT+MEM|+HELP: AT+HAL|OK|"));

    /* AT+VERSION: the configured version and board, the port's chip and the
     * ELF digest cut to 16 hex digits. */
    CHECK(!strcmp(run("AT+VERSION"), "+VERSION: version=3.0.0-dev build=0 board=waveshare-esp32-p4-wifi6-touch-lcd-3-5 hw_rev=rev3 "
                                     "chip=esp32p4 elf=99a77cc48696caa7|OK|"));
    CHECK(!strncmp(run("at+version"), "+VERSION: version=3.0.0-dev ", 28));
    firmware_known = false;
    c.version = NULL;
    c.board = "a b";
    c.hw_rev = "";
    c.build = 1000;
    CHECK(xiaotai_at_diag_configure(&c) == XIAOTAI_OK);
    CHECK(!strcmp(run("AT+VERSION"), "+VERSION: version=- build=1000 board=a_b hw_rev=- chip=- elf=-|OK|"));
    firmware_known = true;
    c = config();
    CHECK(xiaotai_at_diag_configure(&c) == XIAOTAI_OK);

    /* AT+STATUS and AT+HAL come from the sources. */
    s_mode = 0;
    CHECK(!strcmp(run("AT+STATUS"), "+STATUS: net=up call=idle call_gen=6 contacts=4|OK|"));
    CHECK(!strcmp(run("AT+HAL"),
                  "+HAL: needs=0x0000003f present=0x0000007f missing=0x00000000|+HAL-READY: count=2 parts=display,key|OK|"));

    /* AT+MEM: the port's figures, every stage marked and the lowest. */
    const char *mem = run("AT+MEM");
    CHECK(!strncmp(mem, "+MEM: internal_free=", 20));
    CHECK(strstr(mem, " failures=2|"));
    CHECK(strstr(mem, "+MEM-LOW: stages=0 lowest=- stage=-|OK|"));
    CHECK(xiaotai_at_diag_mem_stage("", 1) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_at_diag_mem_stage(NULL, 1) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_at_diag_mem_stage("hal init", 348011) == XIAOTAI_OK);
    CHECK(xiaotai_at_diag_mem_stage("display check", 307011) == XIAOTAI_OK);
    CHECK(xiaotai_at_diag_mem_stage("media check", 275499) == XIAOTAI_OK);
    CHECK(xiaotai_at_diag_mem_stage("display check", 310000) == XIAOTAI_OK); /* the lower stays */
    mem = run("AT+MEM");
    CHECK(strstr(mem, "|+MEM-STAGE: stage=hal_init lowest=348011|+MEM-STAGE: stage=display_check lowest=307011|"
                      "+MEM-STAGE: stage=media_check lowest=275499|+MEM-LOW: stages=3 lowest=275499 "
                      "stage=media_check|OK|"));
    for (unsigned i = 3; i < XIAOTAI_AT_DIAG_STAGES; ++i) {
        char name[16];
        snprintf(name, sizeof name, "s%u", i);
        CHECK(xiaotai_at_diag_mem_stage(name, 400000 + i) == XIAOTAI_OK);
    }
    CHECK(xiaotai_at_diag_mem_stage("one more", 1) == XIAOTAI_ERR_NO_MEM);
    CHECK(xiaotai_at_diag_mem_stage("s5", 1) == XIAOTAI_OK); /* a known one is still lowered */
    CHECK(strstr(run("AT+MEM"), "+MEM-LOW: stages=16 lowest=1 stage=s5|OK|"));
    CHECK(xiaotai_at_diag_mem_stage("a very long stage name that is cut", 5) == XIAOTAI_ERR_NO_MEM);

    /* Safe errors. */
    CHECK(!strcmp(run("AT+NOPE"), "ERROR: NOT_FOUND COMMAND|"));
    CHECK(!strcmp(run("hello"), "ERROR: NOT_FOUND COMMAND|"));
    CHECK(!strcmp(run("AT+RESTART"), "ERROR: NOT_FOUND COMMAND|"));
    CHECK(!strcmp(run("AT+SET wifi x"), "ERROR: NOT_FOUND COMMAND|"));
    CHECK(!strcmp(run("AT+VERSION now"), "ERROR: INVALID_ARG ARGUMENTS|"));
    CHECK(!strcmp(run("AT+MEM\tx"), "ERROR: INVALID_ARG ARGUMENTS|"));
    CHECK(!strcmp(run("AT+VERSION\x01"), "ERROR: INVALID_ARG BAD_CHARACTER|"));
    CHECK(!strcmp(run("AT+VERSION \xe4\xbd\xa0"), "ERROR: INVALID_ARG BAD_CHARACTER|"));
    c.status = NULL;
    c.hal = NULL;
    CHECK(xiaotai_at_diag_configure(&c) == XIAOTAI_OK);
    CHECK(!strcmp(run("AT+STATUS"), "ERROR: NOT_SUPPORTED NO_SOURCE|"));
    CHECK(!strcmp(run("AT+HAL"), "ERROR: NOT_SUPPORTED NO_SOURCE|"));
    c = config();
    CHECK(xiaotai_at_diag_configure(&c) == XIAOTAI_OK);

    /* An over-long line (4 KB, far past the line buffer) overflows nothing:
     * one error at its end, and the next line runs as usual. */
    char huge[4096];
    memset(huge, 'A', sizeof huge - 1);
    huge[sizeof huge - 1] = '\0';
    CHECK(!strcmp(run(huge), "ERROR: INVALID_SIZE LINE_TOO_LONG|"));
    CHECK(!strcmp(run("AT"), "OK|"));
    char edge[XIAOTAI_AT_DIAG_LINE_MAX + 1];
    memset(edge, ' ', sizeof edge - 1);
    memcpy(edge + sizeof edge - 3, "AT", 2);
    edge[sizeof edge - 1] = '\0'; /* 64 characters: one too many */
    CHECK(!strcmp(run(edge), "ERROR: INVALID_SIZE LINE_TOO_LONG|"));
    edge[0] = '\0';
    memset(edge, ' ', XIAOTAI_AT_DIAG_LINE_MAX - 3);
    memcpy(edge + XIAOTAI_AT_DIAG_LINE_MAX - 3, "AT", 3); /* 63 characters: fits */
    CHECK(!strcmp(run(edge), "OK|"));

    /* Input in pieces: CR LF is one line, empty lines are ignored, backspace
     * edits, a spoiled line runs nothing. */
    s_out[0] = '\0';
    s_lines = 0;
    xiaotai_at_diag_feed("\r\n\r\nAT+VER", 10);
    xiaotai_at_diag_feed("SIONX\b\r", 7);
    xiaotai_at_diag_feed("\nAT\x7f\x7f" "AT\r\n", 9);
    CHECK(strstr(s_out, "+VERSION: version=3.0.0-dev") == s_out);
    CHECK(s_lines == 3);
    CHECK(!strcmp(strchr(s_out, '|'), "|OK|OK|"));

    /* Secrets are withheld, the command fails, the rest still shows. */
    s_mode = 1;
    CHECK(!strcmp(run("AT+STATUS"), "+STATUS: net=up|ERROR: FAIL WITHHELD|"));
    s_mode = 2;
    CHECK(!strcmp(run("AT+STATUS"), "ERROR: FAIL WITHHELD|"));
    s_mode = 3;
    CHECK(!strcmp(run("AT+STATUS"), "ERROR: FAIL WITHHELD|"));
    s_mode = 4;
    CHECK(!strcmp(run("AT+STATUS"), "ERROR: FAIL OUTPUT|"));
    s_mode = 5;
    CHECK(!strcmp(run("AT+STATUS"), "+STATUS: v=3.0.0 t=1.2.3.4.5 n=12345.6.7.8 mask=0x0000003f|OK|"));
    s_mode = 6;
    CHECK(!strcmp(run("AT+STATUS"), "ERROR: FAIL WITHHELD|")); /* "psk" is withheld even in a name */
    s_mode = 0;

    xiaotai_at_diag_stats_t stats;
    xiaotai_at_diag_stats(&stats);
    CHECK(stats.too_long == 2);
    CHECK(stats.bad == 2);
    CHECK(stats.withheld == 5);
    CHECK(stats.lines == stats.ok + stats.errors);
    xiaotai_at_diag_reset();
    xiaotai_at_diag_stats(&stats);
    CHECK(stats.lines == 0);
    s_lines = 0;
    xiaotai_at_diag_line("AT");
    CHECK(s_lines == 0); /* forgotten configuration */

    if (s_failures) {
        fprintf(stderr, "at_diag: %d failures\n", s_failures);
        return EXIT_FAILURE;
    }
    printf("at_diag: OK\n");
    return EXIT_SUCCESS;
}
