// SPDX-License-Identifier: MIT
/* Host unit test for port/beken/console.c:
 *   - Verifies ap_cmd / bk_cli mailbox bridge registration without touching UART0
 *   - Covers CLI line enqueue, argument re-quoting, CRLF normalization, truncation,
 *     ring overflow without corrupting queued lines, ring wrap-around
 *   - Covers read polling (0 ms), bounded timeout, cross-thread wakeup, concurrent
 *     producers/writers, and shell_log_raw_data chunking + backpressure. */
#include "xiaotai/port/console.h"
#include "xiaotai/port/os.h"

#include <bk_cli.h>
#include <components/shell_task.h>
#include <driver/uart.h>

#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* -------------------------------------------------------- mock Armino CLI/shell */

static const struct cli_command *s_cmds[8];
static int s_cmd_count;
static int s_uart_init_calls;
static int s_uart_read_calls;
static int s_uart_write_calls;

static pthread_mutex_t s_tx_mu = PTHREAD_MUTEX_INITIALIZER;
static char s_tx_buf[8192];
static size_t s_tx_len;
static size_t s_tx_max_chunk;
static atomic_bool s_tx_fail;

bk_err_t bk_uart_init(uart_id_t id, const uart_config_t *cfg)
{
    (void)id; (void)cfg;
    ++s_uart_init_calls;
    return BK_OK;
}
int bk_uart_read_bytes(uart_id_t id, void *data, uint32_t size, uint32_t timeout_ms)
{
    (void)id; (void)data; (void)size; (void)timeout_ms;
    ++s_uart_read_calls;
    return 0;
}
bk_err_t bk_uart_write_bytes(uart_id_t id, const void *data, uint32_t size)
{
    (void)id; (void)data; (void)size;
    ++s_uart_write_calls;
    return BK_OK;
}

int cli_register_command(const struct cli_command *command)
{
    if (!command || !command->name || !command->function) return 1;
    for (int i = 0; i < s_cmd_count; ++i) {
        if (s_cmds[i] == command) return 0;
    }
    if (s_cmd_count >= (int)(sizeof(s_cmds) / sizeof(s_cmds[0]))) return 1;
    s_cmds[s_cmd_count++] = command;
    return 0;
}

int cli_unregister_command(const struct cli_command *command) { (void)command; return 0; }

int cli_register_commands(const struct cli_command *commands, int num_commands)
{
    for (int i = 0; i < num_commands; ++i) {
        if (cli_register_command(&commands[i]) != 0) return 1;
    }
    return 0;
}

int cli_unregister_commands(const struct cli_command *commands, int num_commands)
{
    (void)commands; (void)num_commands;
    return 0;
}

int shell_log_raw_data(const uint8_t *data, uint16_t data_len)
{
    if (atomic_load(&s_tx_fail)) return 0;
    pthread_mutex_lock(&s_tx_mu);
    if (data_len > s_tx_max_chunk) s_tx_max_chunk = data_len;
    const size_t room = sizeof(s_tx_buf) - s_tx_len;
    const size_t copy = data_len < room ? data_len : room;
    memcpy(s_tx_buf + s_tx_len, data, copy);
    s_tx_len += copy;
    pthread_mutex_unlock(&s_tx_mu);
    return 1;
}

static const struct cli_command *find_cmd(const char *name)
{
    for (int i = 0; i < s_cmd_count; ++i) {
        if (strcmp(s_cmds[i]->name, name) == 0) return s_cmds[i];
    }
    return NULL;
}

static size_t read_line(char *out, size_t cap, uint32_t timeout_ms)
{
    size_t used = 0U;
    while (used + 1U < cap) {
        char ch = 0;
        const size_t n = xiaotai_console_read(&ch, 1U, timeout_ms);
        if (n == 0U) break;
        out[used++] = ch;
        if (ch == '\n') break;
    }
    out[used] = '\0';
    return used;
}

typedef struct {
    const struct cli_command *cmd;
    int id;
    int count;
} producer_arg_t;

static void *delayed_producer(void *arg)
{
    const struct cli_command *xt = (const struct cli_command *)arg;
    xiaotai_delay_ms(15U);
    char rsp[64] = {0};
    char *argv[] = {"xt", "status"};
    xt->function(rsp, (int)sizeof(rsp), 2, argv);
    return NULL;
}

static void *burst_producer(void *arg)
{
    const producer_arg_t *p = (const producer_arg_t *)arg;
    for (int i = 0; i < p->count; ++i) {
        char tag[32];
        snprintf(tag, sizeof(tag), "p%d_%d", p->id, i);
        char rsp[64] = {0};
        char *argv[] = {"xt", "cmd", tag};
        /* Retry briefly if ring is temporarily full under burst load. */
        for (int tries = 0; tries < 50; ++tries) {
            rsp[0] = '\0';
            p->cmd->function(rsp, (int)sizeof(rsp), 3, argv);
            if (rsp[0] == '\0') break;
            xiaotai_delay_ms(2U);
        }
        char out[48];
        snprintf(out, sizeof(out), "out:%s\n", tag);
        (void)xiaotai_console_write(out, strlen(out));
    }
    return NULL;
}

int main(void)
{
    /* 1. Open console with small 128-byte ring to exercise wrap-around & overflow. */
    const xiaotai_console_config_t cfg = {.rx_buffer_bytes = 128U};
    assert(xiaotai_console_open(&cfg) == XIAOTAI_OK);
    assert(s_uart_init_calls == 0 && s_uart_read_calls == 0 && s_uart_write_calls == 0);

    xiaotai_console_info_t info = {0};
    xiaotai_console_info(&info);
    assert(info.present && strcmp(info.device, "ap_cmd") == 0);

    const struct cli_command *xt = find_cmd("xt");
    const struct cli_command *xiaotai = find_cmd("xiaotai");
    assert(xt != NULL && xiaotai != NULL);

    /* 2. Missing args prints usage and does not enqueue anything. */
    char rsp[128] = {0};
    char *empty_argv[] = {"xt"};
    xt->function(rsp, (int)sizeof(rsp), 1, empty_argv);
    assert(strstr(rsp, "usage") != NULL);
    char line[256] = {0};
    assert(xiaotai_console_read(line, sizeof(line), 0U) == 0U);

    /* 3. Enqueue plain + AT commands, re-quoting spaces and empty strings, normalizing CRLF. */
    rsp[0] = '\0';
    char *wifi_argv[] = {"xt", "wifi-set", "Home WiFi", ""};
    xt->function(rsp, (int)sizeof(rsp), 4, wifi_argv);
    assert(rsp[0] == '\0');
    assert(read_line(line, sizeof(line), 10U) > 0U);
    assert(strcmp(line, "wifi-set \"Home WiFi\" \"\"\n") == 0);

    rsp[0] = '\0';
    char *at_argv[] = {"xiaotai", "AT+ROOM", "JOIN", "123456", "1234\r\n"};
    xiaotai->function(rsp, (int)sizeof(rsp), 5, at_argv);
    assert(rsp[0] == '\0');
    assert(read_line(line, sizeof(line), 10U) > 0U);
    assert(strcmp(line, "AT+ROOM JOIN 123456 1234\n") == 0);

    /* 4. Oversized line (> 128-byte ring) truncates cleanly with trailing '\n'
     *    and records rx_overflows without stalling parser. */
    char big_arg[180];
    memset(big_arg, 'A', sizeof(big_arg) - 1U);
    big_arg[sizeof(big_arg) - 1U] = '\0';
    char *big_argv[] = {"xt", big_arg};
    xiaotai_console_stats_t st_before = {0};
    xiaotai_console_stats(&st_before);
    rsp[0] = '\0';
    xt->function(rsp, (int)sizeof(rsp), 2, big_argv);
    assert(strstr(rsp, "truncated") != NULL);
    xiaotai_console_stats_t st_after = {0};
    xiaotai_console_stats(&st_after);
    assert(st_after.rx_overflows > st_before.rx_overflows);
    const size_t got_big = read_line(line, sizeof(line), 10U);
    assert(got_big == 128U && line[got_big - 1U] == '\n');

    /* 5. Ring full rejects incoming line cleanly without corrupting queued lines. */
    char payload50[51];
    memset(payload50, 'B', 50U);
    payload50[50] = '\0';
    char *fill_argv[] = {"xt", payload50};
    rsp[0] = '\0';
    xt->function(rsp, (int)sizeof(rsp), 2, fill_argv);
    assert(rsp[0] == '\0'); /* 51 bytes queued */
    xt->function(rsp, (int)sizeof(rsp), 2, fill_argv);
    assert(rsp[0] == '\0'); /* 102 bytes queued */
    xiaotai_console_stats(&st_before);
    xt->function(rsp, (int)sizeof(rsp), 2, fill_argv); /* needs 51 > 26 free -> full */
    assert(strstr(rsp, "full") != NULL);
    xiaotai_console_stats(&st_after);
    assert(st_after.rx_overflows >= st_before.rx_overflows + 51U);

    /* Queued lines remain intact; draining allows wrap-around enqueue. */
    assert(read_line(line, sizeof(line), 10U) == 51U && line[0] == 'B' && line[50] == '\n');
    assert(read_line(line, sizeof(line), 10U) == 51U && line[0] == 'B' && line[50] == '\n');
    assert(xiaotai_console_read(line, sizeof(line), 0U) == 0U);

    /* 6. Bounded timeout returns 0 promptly; cross-thread enqueue wakes blocked reader. */
    const int64_t t0 = xiaotai_time_us();
    assert(xiaotai_console_read(line, sizeof(line), 25U) == 0U);
    const int64_t elapsed_ms = (xiaotai_time_us() - t0) / 1000LL;
    assert(elapsed_ms >= 20LL && elapsed_ms < 500LL);

    pthread_t prod;
    assert(pthread_create(&prod, NULL, delayed_producer, (void *)xt) == 0);
    const int64_t tw0 = xiaotai_time_us();
    assert(read_line(line, sizeof(line), 500U) == 7U);
    assert(strcmp(line, "status\n") == 0);
    assert((xiaotai_time_us() - tw0) / 1000LL < 400LL);
    assert(pthread_join(prod, NULL) == 0);

    /* 7. Output chunking (<= 128 B per shell_log_raw_data) + backpressure timeout. */
    char long_tx[260];
    memset(long_tx, 'X', 258U);
    long_tx[258] = '\n';
    long_tx[259] = '\0';
    assert(xiaotai_console_write(long_tx, 259U) == XIAOTAI_OK);
    assert(s_tx_max_chunk > 0U && s_tx_max_chunk <= 128U);
    assert(s_tx_len == 260U); /* '\n' expanded to "\r\n" by console_text.c */
    assert(s_tx_buf[258] == '\r' && s_tx_buf[259] == '\n');

    atomic_store(&s_tx_fail, true);
    xiaotai_console_stats(&st_before);
    assert(xiaotai_console_write("drop\n", 5U) == XIAOTAI_ERR_TIMEOUT);
    xiaotai_console_stats(&st_after);
    assert(st_after.tx_timeouts == st_before.tx_timeouts + 1U);
    assert(st_after.tx_dropped >= st_before.tx_dropped + 5U);
    atomic_store(&s_tx_fail, false);

    /* 8. Multi-threaded concurrency safety (2 producers + 1 consumer + concurrent TX). */
    pthread_t p1, p2;
    producer_arg_t a1 = {.cmd = xt, .id = 1, .count = 20};
    producer_arg_t a2 = {.cmd = xt, .id = 2, .count = 20};
    assert(pthread_create(&p1, NULL, burst_producer, &a1) == 0);
    assert(pthread_create(&p2, NULL, burst_producer, &a2) == 0);
    int received = 0;
    while (received < 40) {
        const size_t n = read_line(line, sizeof(line), 200U);
        assert(n > 0U && line[n - 1U] == '\n');
        assert(strncmp(line, "cmd p", 5U) == 0);
        ++received;
    }
    assert(pthread_join(p1, NULL) == 0);
    assert(pthread_join(p2, NULL) == 0);

    /* UART0 must NEVER have been touched across the entire test. */
    assert(s_uart_init_calls == 0 && s_uart_read_calls == 0 && s_uart_write_calls == 0);

    puts("port_beken_console: ok");
    return 0;
}
