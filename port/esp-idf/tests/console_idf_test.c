// SPDX-License-Identifier: MIT
/* Real console entry points with deterministic time and an in-memory CDC FIFO. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "xiaotai/port/console.h"
#include "xiaotai/port/os.h"
#include "tinyusb.h"
#include "vfs_tinyusb.h"

enum fault { NONE, SEM, MAC, DRIVER, ACM, VFS, INPUT, OUTPUT, ERROR_OUTPUT };
static enum fault fail;
static bool sem, ready, signalled, driver, acm, vfs, deliver;
static int streams[3], installs, downloads, resets;
static tinyusb_config_t usb;
static tinyusb_config_cdcacm_t callbacks;
static TickType_t now;
static size_t budget, flushed, used;
static char wire[128];

int64_t xiaotai_time_us(void) { return (int64_t)now * 1000; }
TickType_t xTaskGetTickCount(void) { return now; }
void vTaskDelay(TickType_t ticks) { now += ticks; }
SemaphoreHandle_t xSemaphoreCreateBinary(void)
{
    assert(!sem);
    signalled = false;
    sem = fail != SEM;
    return sem ? &sem : NULL;
}
void vSemaphoreDelete(SemaphoreHandle_t s)
{
    assert(s == &sem && sem && !driver && !acm);
    sem = false;
}
void xSemaphoreGive(SemaphoreHandle_t s)
{
    assert(s == &sem && sem);
    signalled = true;
}
int xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait)
{
    assert(s == &sem && sem && wait);
    if (signalled) {
        signalled = false;
        return pdTRUE;
    }
    if (deliver && wait >= 3) {
        now += 3;
        deliver = false;
        callbacks.callback_rx(0, NULL);
        return pdTRUE;
    }
    now += wait;
    return 0;
}
esp_err_t esp_read_mac(uint8_t *mac, int kind)
{
    assert(kind == ESP_MAC_BASE);
    memset(mac, 0xab, 6);
    return fail == MAC ? ESP_FAIL : ESP_OK;
}
esp_err_t tinyusb_driver_install(const tinyusb_config_t *config)
{
    assert(!driver && config->descriptor.string_count == 5);
    assert(!strcmp(config->descriptor.string[2], "product"));
    assert(!strcmp(config->descriptor.string[3], "AB:AB:AB:AB:AB:AB"));
    if (fail == DRIVER) return ESP_ERR_NO_MEM;
    usb = *config;
    driver = true;
    ++installs;
    return ESP_OK;
}
esp_err_t tinyusb_driver_uninstall(void)
{
    assert(driver && !vfs);
    if (acm) {
        callbacks.callback_rx(0, NULL);
        assert(!signalled);
    }
    driver = false;
    usb = (tinyusb_config_t){0};
    return ESP_OK;
}
esp_err_t tinyusb_cdcacm_init(const tinyusb_config_cdcacm_t *cfg)
{
    assert(!acm && cfg->cdc_port == 0);
    if (fail == ACM) return ESP_FAIL;
    callbacks = *cfg;
    acm = true;
    return ESP_OK;
}
esp_err_t tinyusb_cdcacm_deinit(int itf)
{
    assert(!driver && acm && !itf);
    callbacks = (tinyusb_config_cdcacm_t){0};
    acm = false;
    return ESP_OK;
}
esp_err_t esp_vfs_tusb_cdc_register(int itf, const char *path)
{
    assert(!vfs && acm && !itf && !path);
    if (fail == VFS) return ESP_FAIL;
    vfs = true;
    return ESP_OK;
}
esp_err_t esp_vfs_tusb_cdc_unregister(const char *path)
{
    assert(vfs && !path);
    for (int i = 0; i < 3; ++i) assert(!streams[i]);
    vfs = false;
    return ESP_OK;
}
int fake_close(int fd)
{
    assert(fd >= 0 && fd < 3 && streams[fd] >= 0);
    streams[fd] = -1;
    return 0;
}
int fake_open(const char *path, int flags)
{
    int fd = 0;
    while (fd < 3 && streams[fd] >= 0) ++fd;
    assert(fd < 3 && flags == (fd ? O_WRONLY : O_RDONLY));
    if (!strcmp(path, VFS_TUSB_PATH_DEFAULT)) {
        assert(vfs);
        if ((int)fail == INPUT + fd) return -1;
        streams[fd] = 1;
    } else {
        assert(!strcmp(path, "/dev/console"));
        streams[fd] = 0;
    }
    return fd;
}
bool tud_ready(void) { return ready; }
esp_err_t tinyusb_cdcacm_read(int itf, uint8_t *buf, size_t size, size_t *n)
{
    assert(!itf && size >= 3);
    *n = signalled ? 3 : 0;
    if (*n) memcpy(buf, "Q\r\n", *n);
    signalled = false;
    return ESP_OK;
}
size_t tinyusb_cdcacm_write_queue(int itf, const uint8_t *data, size_t size)
{
    assert(!itf && flushed);
    size_t n = size < budget ? size : budget;
    assert(used + n <= sizeof wire);
    memcpy(wire + used, data, n);
    used += n;
    budget -= n;
    return n;
}
esp_err_t tinyusb_cdcacm_write_flush(int itf, uint32_t timeout)
{
    assert(!itf && !timeout);
    ++flushed;
    return ESP_OK;
}
void esp_restart(void) { ++resets; }
void usb_cdc_download(void) { ++downloads; }
static void lines(bool dtr, bool rts)
{
    cdcacm_event_t event = {.line_state_changed_data = {dtr, rts}};
    callbacks.callback_line_state_changed(0, &event);
}

int main(void)
{
    for (fail = SEM; fail <= ERROR_OUTPUT; ++fail) {
        const int expected = fail == SEM || fail == DRIVER ? XIAOTAI_ERR_NO_MEM : XIAOTAI_FAIL;
        assert(xiaotai_console_open(NULL) == expected);
        assert(!driver && !acm && !vfs && !sem && !callbacks.callback_rx && !usb.event_cb);
        assert(xiaotai_console_write("x", 1) == XIAOTAI_ERR_NOT_SUPPORTED);
        for (int i = 0; i < 3; ++i) assert(!streams[i]);
    }
    fail = NONE;
    int before = installs;
    assert(xiaotai_console_open(NULL) == XIAOTAI_OK);
    assert(xiaotai_console_open(NULL) == XIAOTAI_OK && installs == before + 1);
    for (int i = 0; i < 3; ++i) assert(streams[i] == 1);
    xiaotai_console_info_t info;
    xiaotai_console_info(&info);
    assert(info.present && !strcmp(info.device, "usb-cdc") && !info.baud_rate);

    char data[8];
    assert(!xiaotai_console_read(data, sizeof data, 0) && !now);
    assert(!xiaotai_console_read(data, sizeof data, 7) && now == 7);
    deliver = true;
    assert(xiaotai_console_read(data, sizeof data, 9) == 2 && !memcmp(data, "Q\n", 2) && now == 10);
    assert(xiaotai_console_write("x", 1) == XIAOTAI_FAIL && !used);
    ready = true;
    budget = 1;
    assert(xiaotai_console_write("a\n", 2) == XIAOTAI_ERR_TIMEOUT);
    assert(now == 10 + XIAOTAI_CONSOLE_WRITE_TIMEOUT_MS && used == 1);
    assert(xiaotai_console_write("b", 1) == XIAOTAI_ERR_TIMEOUT && now == 510);
    budget = 3;
    assert(xiaotai_console_write("c\n", 2) == XIAOTAI_OK && !memcmp(wire, "ac\r\n", 4));
    assert(xiaotai_console_write("d", 1) == XIAOTAI_ERR_TIMEOUT && now == 1010);
    xiaotai_console_stats_t stats;
    xiaotai_console_stats(&stats);
    assert(stats.connected && stats.tx_bytes == 4 && stats.tx_timeouts == 3 && stats.tx_dropped == 5);

    lines(true, true);
    lines(false, false);
    lines(false, true);
    tinyusb_event_t detached = {.id = TINYUSB_EVENT_DETACHED};
    tinyusb_event_t attached = {.id = TINYUSB_EVENT_ATTACHED};
    usb.event_cb(&detached, NULL);
    lines(true, false);
    assert(!downloads && !resets);

    /* Missed disconnect followed by reconnect (ATTACHED only) must clear arming. */
    lines(false, true);
    usb.event_cb(&attached, NULL);
    lines(false, false);
    assert(!downloads && !resets);

    lines(false, true);
    lines(true, true);
    usb.event_cb(&attached, NULL);
    lines(true, false);
    assert(!downloads && !resets);

    /* Reconnect via ATTACHED must also clear any stale write-stall latch. */
    assert(xiaotai_console_write("e", 1) == XIAOTAI_ERR_TIMEOUT);
    const TickType_t stalled_at = now;
    assert(xiaotai_console_write("f", 1) == XIAOTAI_ERR_TIMEOUT && now == stalled_at);
    usb.event_cb(&attached, NULL);
    assert(xiaotai_console_write("g", 1) == XIAOTAI_ERR_TIMEOUT &&
           now == stalled_at + XIAOTAI_CONSOLE_WRITE_TIMEOUT_MS);

    /* Forward reset sequences remain intact after reconnect cleanup. */
    lines(false, true);
    lines(true, true);
    lines(true, false);
#if CONFIG_IDF_TARGET_ESP32S31
    assert(downloads == 1);
#else
    assert(!downloads);
#endif
    assert(!resets);
    lines(false, true);
    lines(true, false);
#if CONFIG_IDF_TARGET_ESP32S31
    assert(downloads == 2);
#else
    assert(!downloads);
#endif
    assert(!resets);
    lines(false, true);
    lines(false, false);
    assert(resets == 1);
}
