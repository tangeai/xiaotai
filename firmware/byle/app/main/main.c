// SPDX-License-Identifier: MIT
/* BR28 diagnostic boot. Keep the SDK's _start, main, initcalls and app_core loop. */
#include "system/includes.h"
#include "asm/spi.h"
#include "byle_startup.h"
#include "xiaotai_product_config.h"
#include "xiaotai_sdk_managed.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"

_Static_assert(XIAOTAI_BOARD_KEY_COUNT == 1 && XIAOTAI_SDK_BUTTONS_ACTIVE_LOW &&
               XIAOTAI_SDK_BUTTONS_PULLUP, "expected the single active-low boot key");

_Static_assert(CPU_CORE_NUM == 2 && sizeof(OS_STK) == 4, "BR28 task ABI");
_Static_assert(TCFG_UART0_ENABLE && TCFG_UART0_RX_PORT == NO_CONFIG_PORT,
               "diagnostics require a TX-only console");

/* The SDK task launcher takes stack depths in 32-bit words. */
const struct task_info task_info_table[] = {
    {"app_core", 1, 0, 1536, 1024},
    {"sys_event", 6, 0, 256, 0},
    {"systimer", 6, 0, 128, 0},
    {NULL, 0, 0, 0, 0}
};

/* The BR28 port manager queries SPI1 even with no device attached. */
const struct spi_platform_data spi1_p_data = {
    .port = {NO_CONFIG_PORT, NO_CONFIG_PORT, NO_CONFIG_PORT, NO_CONFIG_PORT, NO_CONFIG_PORT},
    .mode = TCFG_HW_SPI1_MODE,
    .role = TCFG_HW_SPI1_ROLE,
    .clk = TCFG_HW_SPI1_BAUD,
};

UART0_PLATFORM_DATA_BEGIN(boot_uart)
    .tx_pin = TCFG_UART0_TX_PORT,
    .rx_pin = TCFG_UART0_RX_PORT,
    .baudrate = TCFG_UART0_BAUDRATE,
    .flags = UART_DEBUG,
UART0_PLATFORM_DATA_END()

void debug_uart_init(const struct uart_platform_data *data)
{
    uart_init(data ? data : &boot_uart);
}

/* Native idle policy when no timeout is pending. 0 requests a 100 ms wake,
 * 1 allows indefinite sleep. There is no charger/power-key policy here. */
int eSystemConfirmStopStatus(void)
{
    return 0;
}

/* Keep the SDK hook visible in the final disassembly for boot verification. */
__attribute__((noinline)) void app_main(void)
{
    if (!byle_time_init()) {
        puts("BR28 boot: time sampler unavailable\n");
        return;
    }
    xiaotai_log_start();
    if (!byle_log_ready()) {
        puts("BR28 boot: log task unavailable\n");
        return;
    }
    if (!byle_ble_rx_check()) {
        puts("BR28 boot: BLE frame self-test failed\n");
        return;
    }
    if (!byle_uart_tx_check()) {
        puts("BR28 boot: UART queue self-test failed\n");
        return;
    }
    xiaotai_mem_stats_t heap;
    xiaotai_mem_stats(XIAOTAI_MEM_INTERNAL, &heap);
    XIAOTAI_LOGI("boot", "BR28 minimal heap_free=%u heap_min=%u board=%s product=%s",
                 (unsigned)heap.free, (unsigned)heap.minimum_free, XIAOTAI_BOARD_ID, XIAOTAI_PRODUCT_ID);
}
