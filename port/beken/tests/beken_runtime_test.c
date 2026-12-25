// SPDX-License-Identifier: MIT
/* Host unit test for port/beken/ runtime primitives: mem.c (SRAM vs PSRAM,
 * alignment, honest largest_block==0), sys.c, log.c, scratch.c, console.c,
 * and wifi.c (uint8_t channel + scan/status). */
#include "wifi_bk.h"
#include "xiaotai/port/console.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/scratch.h"
#include "xiaotai/port/sys.h"

#include <bk_cli.h>
#include <components/log.h>
#include <components/netif.h>
#include <components/shell_task.h>
#include <components/system.h>
#include <driver/flash_partition.h>
#include <driver/trng.h>
#include <modules/wifi.h>
#include <os/mem.h>
#include <os/os.h>

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void scratch_bk_test_reset(void);

/* Satisfy host/os.c ledger hooks without pulling in port/host/mem.c. */
void xiaotai_mem_host_task_open(const void *task, const char *name, xiaotai_mem_kind_t kind,
                                size_t bytes, uintptr_t site)
{
    (void)task; (void)name; (void)kind; (void)bytes; (void)site;
}
void xiaotai_mem_host_task_close(const void *task) { (void)task; }
void xiaotai_mem_host_buffer_site(const void *buffer, uintptr_t site) { (void)buffer; (void)site; }

/* -------------------------------------------------------- mock Armino hooks */

static int s_sram_allocs, s_sram_frees;
static int s_psram_allocs, s_psram_frees;
static size_t s_psram_total = 16U * 1024U * 1024U;
static uint8_t s_printf_enable = 1U;
static uint8_t s_printf_sync = 0U;
static uint8_t s_flash[8192];
static bk_logic_partition_t s_flash_info = {.partition_start_addr = 0U, .partition_length = sizeof(s_flash)};
static char s_shell_tx[256];
static size_t s_shell_tx_len;
static const struct cli_command *s_cli_xt;
static wifi_ap_config_t s_last_ap_cfg;
static wifi_sta_config_t s_last_sta_cfg;
static wifi_scan_ap_info_t s_scan_aps[2] = {
    {.ssid = "HomeWiFi", .rssi = -45, .channel = 6, .security = WIFI_SECURITY_WPA2_MIXED},
    {.ssid = "OpenGuest", .rssi = -70, .channel = 11, .security = WIFI_SECURITY_NONE},
};

void *os_malloc(size_t size) { ++s_sram_allocs; return malloc(size); }
void os_free(void *ptr) { ++s_sram_frees; free(ptr); }
void *psram_malloc(size_t size) { ++s_psram_allocs; return malloc(size); }
void psram_free(void *ptr) { ++s_psram_frees; free(ptr); }

size_t rtos_get_total_heap_size(void) { return 640U * 1024U; }
size_t rtos_get_free_heap_size(void) { return 300U * 1024U; }
size_t rtos_get_minimum_free_heap_size(void) { return 256U * 1024U; }
size_t rtos_get_psram_total_heap_size(void) { return s_psram_total; }
size_t rtos_get_psram_free_heap_size(void) { return 10U * 1024U * 1024U; }
size_t rtos_get_psram_minimum_free_heap_size(void) { return 8U * 1024U * 1024U; }

uint32_t bk_rand(void) { return 0x12345678U; }
void bk_reboot(void) {}
void bk_set_printf_enable(uint8_t enable) { s_printf_enable = enable; }
void bk_set_printf_sync(uint8_t enable) { s_printf_sync = enable; }
bk_err_t bk_get_mac(uint8_t *mac, mac_type_t type)
{
    (void)type;
    static const uint8_t kMac[6] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x01};
    memcpy(mac, kMac, sizeof(kMac));
    return BK_OK;
}

bk_err_t bk_wifi_sta_set_config(const wifi_sta_config_t *config) { s_last_sta_cfg = *config; return BK_OK; }
bk_err_t bk_wifi_sta_start(void) { return BK_OK; }
bk_err_t bk_wifi_sta_stop(void) { return BK_OK; }
bk_err_t bk_wifi_ap_set_config(const wifi_ap_config_t *config) { s_last_ap_cfg = *config; return BK_OK; }
bk_err_t bk_wifi_ap_start(void) { return BK_OK; }
bk_err_t bk_wifi_ap_stop(void) { return BK_OK; }
bk_err_t bk_wifi_scan_start(const void *scan_config) { (void)scan_config; return BK_OK; }
bk_err_t bk_wifi_scan_get_result(wifi_scan_result_t *res)
{
    res->ap_num = 2;
    res->aps = s_scan_aps;
    return BK_OK;
}
void bk_wifi_scan_free_result(wifi_scan_result_t *res) { res->aps = NULL; res->ap_num = 0; }
bk_err_t bk_wifi_sta_get_link_status(wifi_link_status_t *st)
{
    st->state = WIFI_LINKSTATE_STA_GOT_IP;
    st->rssi = -52;
    return BK_OK;
}
bk_err_t bk_netif_get_ip4_config(netif_if_t ifx, netif_ip4_config_t *cfg)
{
    (void)ifx;
    strcpy(cfg->ip, "192.168.4.2");
    return BK_OK;
}

const bk_logic_partition_t *bk_flash_partition_get_info(bk_partition_t part)
{
    (void)part;
    return &s_flash_info;
}
bk_err_t bk_flash_partition_erase(bk_partition_t part, uint32_t offset, uint32_t size)
{
    (void)part;
    memset(s_flash + offset, 0xFF, size);
    return BK_OK;
}
bk_err_t bk_flash_partition_write(bk_partition_t part, const uint8_t *buf, uint32_t offset, uint32_t size)
{
    (void)part;
    memcpy(s_flash + offset, buf, size);
    return BK_OK;
}
bk_err_t bk_flash_partition_read(bk_partition_t part, uint8_t *buf, uint32_t offset, uint32_t size)
{
    (void)part;
    memcpy(buf, s_flash + offset, size);
    return BK_OK;
}

int cli_register_commands(const struct cli_command *commands, int num_commands)
{
    for (int i = 0; i < num_commands; ++i) {
        if (commands[i].name && strcmp(commands[i].name, "xt") == 0) {
            s_cli_xt = &commands[i];
        }
    }
    return 0;
}
int shell_log_raw_data(const uint8_t *data, uint16_t data_len)
{
    const size_t room = sizeof(s_shell_tx) - s_shell_tx_len;
    const size_t n = data_len < room ? data_len : room;
    memcpy(s_shell_tx + s_shell_tx_len, data, n);
    s_shell_tx_len += n;
    return 1;
}

int main(void)
{
    /* 1. Memory routing + honest largest_block == 0 (never masquerade total free). */
    assert(xiaotai_mem_has_external());
    void *bulk = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, 256U);
    void *internal = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 16U, 4U);
    void *aligned = xiaotai_mem_aligned(XIAOTAI_MEM_DMA, 64U, 128U);
    assert(bulk && internal && aligned);
    assert(xiaotai_mem_is_external(bulk));
    assert(!xiaotai_mem_is_external(internal));
    assert(!xiaotai_mem_is_external(aligned));
    assert(((uintptr_t)aligned % 64U) == 0U);
    assert(s_psram_allocs == 1 && s_sram_allocs == 2);
    assert(xiaotai_mem_aligned(XIAOTAI_MEM_DMA, 6U, 32U) == NULL);

    xiaotai_mem_sample();
    xiaotai_mem_stats_t st = {0};
    xiaotai_mem_stats(XIAOTAI_MEM_BULK, &st);
    assert(st.total == 16U * 1024U * 1024U && st.samples == 1U);
    assert(st.largest_block == 0U && st.minimum_largest_block == 0U);
    xiaotai_mem_free(bulk);
    xiaotai_mem_free(internal);
    xiaotai_mem_free(aligned);
    assert(s_psram_frees == 1 && s_sram_frees == 2);

    /* Without external PSRAM, XIAOTAI_MEM_BULK MUST fall back to internal SRAM. */
    s_psram_total = 0U;
    assert(!xiaotai_mem_has_external());
    void *fallback = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1U, 128U);
    assert(fallback != NULL && !xiaotai_mem_is_external(fallback));
    assert(s_psram_allocs == 1 && s_sram_allocs == 3);
    xiaotai_mem_free(fallback);
    assert(s_psram_frees == 1 && s_sram_frees == 3);
    s_psram_total = 16U * 1024U * 1024U;
    assert(xiaotai_mem_has_external());

    xiaotai_mem_rtc_stats_t rtc = {0};
    assert(xiaotai_mem_rtc_stats(&rtc) == XIAOTAI_ERR_NOT_SUPPORTED);

    /* 2. System identity and TRNG. */
    xiaotai_firmware_t fw = {0};
    xiaotai_firmware(&fw);
    assert(strcmp(fw.chip, "bk7258") == 0 && fw.cores == 2U);
    assert(xiaotai_random() == 0x12345678U);

    /* 3. System log threshold. */
    assert(xiaotai_log_set_system_level(XIAOTAI_LOG_LEVEL_DEBUG) == XIAOTAI_OK);
    assert(xiaotai_log_system_level() == XIAOTAI_LOG_LEVEL_DEBUG && s_printf_sync == 1U);
    assert(xiaotai_log_set_system_level(XIAOTAI_LOG_LEVEL_WARN) == XIAOTAI_OK);
    xiaotai_log_quiet_for_restart();
    assert(s_printf_enable == 0U);

    /* 4. Scratch flash partition erase/write/read and sector alignment checks. */
    scratch_bk_test_reset();
    assert(xiaotai_scratch_size() == sizeof(s_flash));
    assert(xiaotai_scratch_erase(1U, XIAOTAI_SCRATCH_SECTOR) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_scratch_erase(0U, XIAOTAI_SCRATCH_SECTOR) == XIAOTAI_OK);
    const uint8_t pat[4] = {0x12, 0x34, 0x56, 0x78};
    uint8_t got[4] = {0};
    assert(xiaotai_scratch_write(16U, pat, sizeof(pat)) == XIAOTAI_OK);
    assert(xiaotai_scratch_read(16U, got, sizeof(got)) == XIAOTAI_OK);
    assert(memcmp(pat, got, sizeof(pat)) == 0);

    /* 5. Console open/info/write/read over ap_cmd / bk_cli mailbox bridge. */
    assert(xiaotai_console_open(NULL) == XIAOTAI_OK);
    assert(s_cli_xt != NULL);
    xiaotai_console_info_t cinfo = {0};
    xiaotai_console_info(&cinfo);
    assert(cinfo.present && strcmp(cinfo.device, "ap_cmd") == 0 && cinfo.baud_rate == 0U);
    assert(xiaotai_console_write("ok", 2U) == XIAOTAI_OK);
    assert(s_shell_tx_len == 2U && memcmp(s_shell_tx, "ok", 2U) == 0);
    char cli_rsp[64] = {0};
    char *ping_argv[] = {"xt", "ping"};
    s_cli_xt->function(cli_rsp, (int)sizeof(cli_rsp), 2, ping_argv);
    char rx_buf[16] = {0};
    assert(xiaotai_console_read(rx_buf, sizeof(rx_buf), 10U) == 5U);
    assert(memcmp(rx_buf, "ping\n", 5U) == 0);

    /* 6. Wi-Fi wrapper: uint8_t channel assignment (398cab28 wifi_types.h:542),
     * open/WPA config, scan with int ap_num, and status reporting. */
    assert(xiaotai_bk_wifi_ap_start("XiaoTai-Setup", "12345678", 6U) == XIAOTAI_OK);
    assert(strcmp(s_last_ap_cfg.ssid, "XiaoTai-Setup") == 0);
    assert(s_last_ap_cfg.channel == 6U);
    assert(xiaotai_bk_wifi_ap_start("OpenAP", NULL, 99U) == XIAOTAI_OK);
    assert(s_last_ap_cfg.channel == 0U && s_last_ap_cfg.security == WIFI_SECURITY_NONE);
    assert(xiaotai_bk_wifi_sta_connect("HomeWiFi", NULL) == XIAOTAI_OK);
    assert(s_last_sta_cfg.password[0] == '\0' && s_last_sta_cfg.security == WIFI_SECURITY_NONE);
    xiaotai_bk_wifi_ap_t aps[4];
    size_t count = 0U;
    assert(xiaotai_bk_wifi_scan(aps, 4U, &count) == XIAOTAI_OK && count == 2U);
    assert(strcmp(aps[0].ssid, "HomeWiFi") == 0 && aps[0].secure && aps[0].channel == 6U);
    assert(strcmp(aps[1].ssid, "OpenGuest") == 0 && !aps[1].secure);
    xiaotai_bk_wifi_status_t wst = {0};
    assert(xiaotai_bk_wifi_status(&wst) == XIAOTAI_OK);
    assert(wst.connected && wst.ap_active && strcmp(wst.ip, "192.168.4.2") == 0 && wst.mac[5] == 0x01U);
    assert(xiaotai_bk_wifi_ap_stop() == XIAOTAI_OK);

    puts("port_beken_runtime: ok");
    return 0;
}
