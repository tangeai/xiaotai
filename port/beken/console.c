// SPDX-License-Identifier: MIT
/* Console I/O backend on Beken BK7258 UART under port/common/console_text.c. */
#include "console_internal.h"
#include "bk_internal.h"

#include <driver/uart.h>
#include <stdatomic.h>
#include "xiaotai/port/os.h"

#ifndef XIAOTAI_BK_CONSOLE_UART
#define XIAOTAI_BK_CONSOLE_UART UART_ID_0
#endif

#ifndef XIAOTAI_BK_CONSOLE_BAUD
#define XIAOTAI_BK_CONSOLE_BAUD 115200U
#endif

static xiaotai_mutex_t s_io_lock;
static atomic_bool s_io_lock_ready XIAOTAI_BK_SPINLOCK_ATTR;
static bool s_uart_opened;
static bool s_bulk_active;
static unsigned s_saved_priority;

static void ensure_io_lock(void)
{
    if (!atomic_load_explicit(&s_io_lock_ready, memory_order_acquire)) {
        if (xiaotai_mutex_init(&s_io_lock) == XIAOTAI_OK) {
            atomic_store_explicit(&s_io_lock_ready, true, memory_order_release);
        }
    }
}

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
    ensure_io_lock();
    if (atomic_load_explicit(&s_io_lock_ready, memory_order_acquire)) {
        (void)xiaotai_mutex_lock(&s_io_lock, XIAOTAI_WAIT_FOREVER);
    }
}

void console_io_unlock(void)
{
    if (atomic_load_explicit(&s_io_lock_ready, memory_order_acquire)) {
        xiaotai_mutex_unlock(&s_io_lock);
    }
}

xiaotai_err_t console_io_open(size_t rx)
{
    (void)rx;
    ensure_io_lock();
    if (console_backend) return console_backend->open(rx);
    if (!s_uart_opened) {
        const uart_config_t cfg = {
            .baud_rate = XIAOTAI_BK_CONSOLE_BAUD,
            .data_bits = UART_DATA_8_BITS,
            .parity = UART_PARITY_NONE,
            .stop_bits = UART_STOP_BITS_1,
            .flow_ctrl = UART_FLOWCTRL_DISABLE,
            .src_clk = UART_SCLK_XTAL_26M,
        };
        const bk_err_t rc = bk_uart_init(XIAOTAI_BK_CONSOLE_UART, &cfg);
        if (rc != BK_OK) return bk_err_to_xiaotai(rc);
        s_uart_opened = true;
    }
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
        .device = "uart0",
        .baud_rate = XIAOTAI_BK_CONSOLE_BAUD,
        .present = true,
    };
}

size_t console_io_read(char *data, size_t size, uint32_t timeout_ms)
{
    if (console_backend) return console_backend->read(data, size, timeout_ms);
    if (!data || size == 0U) return 0U;
    const int n = bk_uart_read_bytes(XIAOTAI_BK_CONSOLE_UART, data, (uint32_t)size, timeout_ms);
    return n > 0 ? (size_t)n : 0U;
}

bool console_io_connected(void)
{
    if (console_backend) return console_backend->connected();
    return s_uart_opened;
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
    const bk_err_t rc = bk_uart_write_bytes(XIAOTAI_BK_CONSOLE_UART, data, (uint32_t)size);
    if (rc != BK_OK) return bk_err_to_xiaotai(rc);
    *accepted = size;
    return XIAOTAI_OK;
}
