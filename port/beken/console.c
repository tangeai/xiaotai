// SPDX-License-Identifier: MIT
/* Console I/O backend on Beken BK7258 AP over Armino ap_cmd / bk_cli mailbox
 * bridge under port/common/console_text.c.
 *
 * On BK7258 dual-core SMP, CP owns UART0 (CONFIG_UART_PRINT_PORT=0) and forwards
 * `ap_cmd <cmd...>` lines over MB_CHNL_LOG mailbox to AP's shell_task / bk_cli,
 * while AP prints via shell_log_raw_data() back to CP's UART0. AP must never
 * reinitialize or read UART_ID_0 directly, which would contend with CP's serial
 * log and command channel. */
#include "console_internal.h"
#include "bk_internal.h"

#include <bk_cli.h>
#include <components/shell_task.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "xiaotai/port/os.h"

#ifndef XIAOTAI_BK_CONSOLE_RX_CAP
#define XIAOTAI_BK_CONSOLE_RX_CAP 1024U
#endif

#ifndef XIAOTAI_BK_CONSOLE_RX_MIN
#define XIAOTAI_BK_CONSOLE_RX_MIN 64U
#endif

/* Keep each raw log chunk <= SHELL_LOG_BUF1_LEN (136 B in bk_avdk_smp 398cab28
 * shell_task.c:72) so shell_log_raw_data() uses the static SRAM log pool. */
#ifndef XIAOTAI_BK_CONSOLE_TX_CHUNK
#define XIAOTAI_BK_CONSOLE_TX_CHUNK 128U
#endif

static xiaotai_mutex_t s_io_lock;
static xiaotai_mutex_t s_rx_lock;
static xiaotai_signal_t s_rx_signal;
static atomic_int s_sync_state XIAOTAI_BK_SPINLOCK_ATTR; /* 0=uninit, 1=initing, 2=ready */
static atomic_bool s_opened XIAOTAI_BK_SPINLOCK_ATTR;
static bool s_cli_registered;
static bool s_bulk_active;
static unsigned s_saved_priority;

static char s_rx_ring[XIAOTAI_BK_CONSOLE_RX_CAP];
static size_t s_rx_cap = XIAOTAI_BK_CONSOLE_RX_CAP;
static size_t s_rx_head;
static size_t s_rx_tail;
static size_t s_rx_len;

static bool ensure_sync(void)
{
    int state = atomic_load_explicit(&s_sync_state, memory_order_acquire);
    if (state == 2) return true;

    int expected = 0;
    if (atomic_compare_exchange_strong_explicit(&s_sync_state, &expected, 1,
                                                memory_order_acq_rel, memory_order_acquire)) {
        if (xiaotai_mutex_init(&s_io_lock) != XIAOTAI_OK) {
            atomic_store_explicit(&s_sync_state, 0, memory_order_release);
            return false;
        }
        if (xiaotai_mutex_init(&s_rx_lock) != XIAOTAI_OK) {
            xiaotai_mutex_deinit(&s_io_lock);
            atomic_store_explicit(&s_sync_state, 0, memory_order_release);
            return false;
        }
        if (xiaotai_signal_init(&s_rx_signal) != XIAOTAI_OK) {
            xiaotai_mutex_deinit(&s_rx_lock);
            xiaotai_mutex_deinit(&s_io_lock);
            atomic_store_explicit(&s_sync_state, 0, memory_order_release);
            return false;
        }
        atomic_store_explicit(&s_sync_state, 2, memory_order_release);
        return true;
    }

    while ((state = atomic_load_explicit(&s_sync_state, memory_order_acquire)) == 1) {
        xiaotai_delay_ms(1U);
    }
    return state == 2;
}

static void write_cli_rsp(char *buf, int cap, const char *msg)
{
    if (!buf || cap <= 0 || !msg) return;
    (void)snprintf(buf, (size_t)cap, "%s", msg);
}

static void append_char(char *dst, size_t max_len, size_t *used, size_t *dropped, char ch)
{
    if (*used < max_len) {
        dst[(*used)++] = ch;
    } else {
        ++(*dropped);
    }
}

static bool enqueue_ring_line(const char *line, size_t len)
{
    const size_t total = len + 1U; /* payload + '\n' */
    if (!xiaotai_mutex_lock(&s_rx_lock, XIAOTAI_WAIT_FOREVER)) {
        console_note_rx_overflow(total);
        return false;
    }
    const size_t free_space = s_rx_cap - s_rx_len;
    if (total > free_space) {
        xiaotai_mutex_unlock(&s_rx_lock);
        console_note_rx_overflow(total);
        return false;
    }
    const size_t first = (len <= s_rx_cap - s_rx_tail) ? len : (s_rx_cap - s_rx_tail);
    if (first > 0U) {
        memcpy(s_rx_ring + s_rx_tail, line, first);
    }
    const size_t second = len - first;
    if (second > 0U) {
        memcpy(s_rx_ring, line + first, second);
    }
    size_t tail = (s_rx_tail + len) % s_rx_cap;
    s_rx_ring[tail] = '\n';
    s_rx_tail = (tail + 1U) % s_rx_cap;
    s_rx_len += total;
    xiaotai_mutex_unlock(&s_rx_lock);
    xiaotai_signal_give(&s_rx_signal);
    return true;
}

static size_t pop_ring_bytes(char *dst, size_t max_bytes)
{
    if (!xiaotai_mutex_lock(&s_rx_lock, XIAOTAI_WAIT_FOREVER)) return 0U;
    const size_t avail = s_rx_len;
    const size_t take = avail < max_bytes ? avail : max_bytes;
    if (take > 0U) {
        const size_t first = (take <= s_rx_cap - s_rx_head) ? take : (s_rx_cap - s_rx_head);
        memcpy(dst, s_rx_ring + s_rx_head, first);
        const size_t second = take - first;
        if (second > 0U) {
            memcpy(dst + first, s_rx_ring, second);
        }
        s_rx_head = (s_rx_head + take) % s_rx_cap;
        s_rx_len -= take;
    }
    xiaotai_mutex_unlock(&s_rx_lock);
    return take;
}

static void bk_console_cli_cmd(char *pcWriteBuffer, int xWriteBufferLen, int argc, char **argv)
{
    if (!atomic_load_explicit(&s_opened, memory_order_acquire) || !ensure_sync()) {
        write_cli_rsp(pcWriteBuffer, xWriteBufferLen, "ERR: console not open\r\n");
        return;
    }
    if (argc < 2 || !argv || !argv[1]) {
        write_cli_rsp(pcWriteBuffer, xWriteBufferLen, "usage: xt <command> [args...]\r\n");
        return;
    }

    const size_t max_payload = s_rx_cap - 1U;
    char line[XIAOTAI_BK_CONSOLE_RX_CAP];
    size_t used = 0U;
    size_t dropped = 0U;

    const bool is_at = (strncmp(argv[1], "AT", 2) == 0);
    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i] ? argv[i] : "";
        size_t alen = strlen(arg);
        while (alen > 0U && (arg[alen - 1U] == '\r' || arg[alen - 1U] == '\n')) {
            --alen;
        }
        if (i == 1 && alen == 0U) {
            write_cli_rsp(pcWriteBuffer, xWriteBufferLen, "usage: xt <command> [args...]\r\n");
            return;
        }
        if (i > 1) {
            append_char(line, max_payload, &used, &dropped, ' ');
        }
        /* Re-quote empty or whitespace-containing arguments for plain commands
         * (e.g. `ap_cmd xt wifi-set "Home WiFi" ""`) because Armino's CLI parser
         * strips outer quotes before invoking command->function. */
        bool quote = false;
        if (!is_at && i >= 2) {
            if (alen == 0U) {
                quote = true;
            } else {
                for (size_t j = 0U; j < alen; ++j) {
                    if (arg[j] == ' ' || arg[j] == '\t') {
                        quote = true;
                        break;
                    }
                }
            }
        }
        if (quote) append_char(line, max_payload, &used, &dropped, '"');
        for (size_t j = 0U; j < alen; ++j) {
            const char ch = (arg[j] == '\r' || arg[j] == '\n') ? ' ' : arg[j];
            append_char(line, max_payload, &used, &dropped, ch);
        }
        if (quote) append_char(line, max_payload, &used, &dropped, '"');
    }

    if (used == 0U) {
        write_cli_rsp(pcWriteBuffer, xWriteBufferLen, "usage: xt <command> [args...]\r\n");
        return;
    }
    if (dropped > 0U) {
        console_note_rx_overflow(dropped);
    }
    if (!enqueue_ring_line(line, used)) {
        write_cli_rsp(pcWriteBuffer, xWriteBufferLen, "ERR: console rx full\r\n");
        return;
    }
    if (dropped > 0U) {
        write_cli_rsp(pcWriteBuffer, xWriteBufferLen, "WARN: line truncated\r\n");
    }
}

static const struct cli_command s_cli_cmds[] = {
    {"xt", "xt <cmd> [args...] (forward line to xiaotai console)", bk_console_cli_cmd},
    {"xiaotai", "xiaotai <cmd> [args...] (alias of xt)", bk_console_cli_cmd},
};

void xiaotai_console_bulk(bool active)
{
    if (active == s_bulk_active) return;
    s_bulk_active = active;
    if (active) {
        (void)xiaotai_task_set_current_priority(1U, &s_saved_priority);
    } else {
        (void)xiaotai_task_set_current_priority(s_saved_priority, NULL);
    }
}

void console_io_lock(void)
{
    if (ensure_sync()) {
        (void)xiaotai_mutex_lock(&s_io_lock, XIAOTAI_WAIT_FOREVER);
    }
}

void console_io_unlock(void)
{
    if (atomic_load_explicit(&s_sync_state, memory_order_acquire) == 2) {
        xiaotai_mutex_unlock(&s_io_lock);
    }
}

xiaotai_err_t console_io_open(size_t rx)
{
    if (!ensure_sync()) return XIAOTAI_ERR_NO_MEM;
    if (console_backend) return console_backend->open(rx);

    console_io_lock();
    if (!atomic_load_explicit(&s_opened, memory_order_acquire)) {
        size_t cap = rx ? rx : XIAOTAI_BK_CONSOLE_RX_CAP;
        if (cap < XIAOTAI_BK_CONSOLE_RX_MIN) cap = XIAOTAI_BK_CONSOLE_RX_MIN;
        if (cap > XIAOTAI_BK_CONSOLE_RX_CAP) cap = XIAOTAI_BK_CONSOLE_RX_CAP;
        s_rx_cap = cap;
        s_rx_head = 0U;
        s_rx_tail = 0U;
        s_rx_len = 0U;
        if (!s_cli_registered) {
            if (cli_register_commands(s_cli_cmds, (int)(sizeof(s_cli_cmds) / sizeof(s_cli_cmds[0]))) != 0) {
                console_io_unlock();
                return XIAOTAI_ERR_NO_MEM;
            }
            s_cli_registered = true;
        }
        atomic_store_explicit(&s_opened, true, memory_order_release);
    }
    console_io_unlock();
    return XIAOTAI_OK;
}

void xiaotai_console_info(xiaotai_console_info_t *info)
{
    if (!info) return;
    if (console_backend) {
        *info = (xiaotai_console_info_t){.device = console_backend->device, .present = true};
        return;
    }
    *info = (xiaotai_console_info_t){
        .device = "ap_cmd",
        .baud_rate = 0U,
        .present = true,
    };
}

size_t console_io_read(char *data, size_t size, uint32_t timeout_ms)
{
    if (console_backend) return console_backend->read(data, size, timeout_ms);
    if (!data || size == 0U || !atomic_load_explicit(&s_opened, memory_order_acquire) || !ensure_sync()) {
        return 0U;
    }

    const int64_t start_us = xiaotai_time_us();
    for (;;) {
        const size_t got = pop_ring_bytes(data, size);
        if (got > 0U) return got;
        if (timeout_ms == 0U) return 0U;

        uint32_t wait_ms = timeout_ms;
        if (timeout_ms != XIAOTAI_WAIT_FOREVER) {
            const int64_t elapsed_us = xiaotai_time_us() - start_us;
            const int64_t budget_us = (int64_t)timeout_ms * 1000LL;
            if (elapsed_us >= budget_us) return 0U;
            const int64_t rem_us = budget_us - elapsed_us;
            wait_ms = (uint32_t)((rem_us + 999LL) / 1000LL);
            if (wait_ms == 0U) wait_ms = 1U;
        }
        if (!xiaotai_signal_take(&s_rx_signal, wait_ms)) {
            return pop_ring_bytes(data, size);
        }
    }
}

bool console_io_connected(void)
{
    if (console_backend) return console_backend->connected();
    return atomic_load_explicit(&s_opened, memory_order_acquire);
}

xiaotai_err_t console_io_flush(void)
{
    if (console_backend) return console_backend->flush();
    return XIAOTAI_OK;
}

xiaotai_err_t console_io_write(const char *data, size_t size, size_t *accepted)
{
    *accepted = 0U;
    if (console_backend) return console_backend->write(data, size, accepted);
    if (!data && size > 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (size == 0U) return XIAOTAI_OK;
    if (!atomic_load_explicit(&s_opened, memory_order_acquire)) return XIAOTAI_ERR_INVALID_STATE;

    size_t sent = 0U;
    while (sent < size) {
        size_t chunk = size - sent;
        if (chunk > XIAOTAI_BK_CONSOLE_TX_CHUNK) {
            chunk = XIAOTAI_BK_CONSOLE_TX_CHUNK;
        }
        if (shell_log_raw_data((const uint8_t *)(data + sent), (uint16_t)chunk) == 0) {
            *accepted = sent;
            return XIAOTAI_ERR_TIMEOUT;
        }
        sent += chunk;
    }
    *accepted = sent;
    return XIAOTAI_OK;
}
