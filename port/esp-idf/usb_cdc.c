// SPDX-License-Identifier: MIT
/* ESP-IDF: the console on the USB OTG port, one CDC-ACM serial port of a
 * TinyUSB device (esp_tinyusb).
 *
 * Input stays in TinyUSB's receive FIFO, which refuses the host's next packet
 * while it is full, so nothing is lost and the console's own receive buffer is
 * not needed. Output goes through the same transmit FIFO as the standard
 * streams, which esp_tinyusb's VFS driver sends there; the console's output
 * lock is the stdout lock, so the two never interleave.
 *
 * A device that is not ready takes no bytes. A write that waited
 * XIAOTAI_CONSOLE_WRITE_TIMEOUT_MS for room marks the port stalled; until the
 * host takes bytes again, writes that find the FIFO full give up at once
 * instead of waiting each time. The VFS driver never waits: while DTR is off
 * TinyUSB lets it overwrite the oldest bytes. */
#include "usb_cdc.h"

#include <fcntl.h>
#include <unistd.h>
#include <stdatomic.h>
#include <stdio.h>
#include "sdkconfig.h"
#include "xiaotai/port/console.h"

#include "esp_mac.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "tinyusb.h"
#include "tinyusb_cdc_acm.h"
#include "vfs_tinyusb.h"
#include "tinyusb_default_config.h"

#define ITF TINYUSB_CDC_ACM_0

static SemaphoreHandle_t s_rx_ready;
static atomic_bool s_stalled;
static atomic_bool s_active;
/* Line state, seen only by the TinyUSB task. */
static bool s_armed, s_prev_rts;

static char s_serial[18];
static const char *s_strings[] = {
    (const char[]){0x09, 0x04},             /* 0: English (0x0409) */
    CONFIG_TINYUSB_DESC_MANUFACTURER_STRING, /* 1 */
    NULL,                                   /* 2: product, from the config */
    s_serial,                               /* 3: the chip's MAC */
    CONFIG_TINYUSB_DESC_CDC_STRING,          /* 4: the CDC interface */
};

static TickType_t ticks(uint32_t ms)
{
    const uint64_t rounded = ((uint64_t)ms * configTICK_RATE_HZ + 999U) / 1000U;
    return rounded >= portMAX_DELAY ? portMAX_DELAY - 1 : (TickType_t)rounded;
}

/* ---- console backend ---- */

static xiaotai_err_t backend_open(size_t rx)
{
    (void)rx; /* TinyUSB's FIFO (CONFIG_TINYUSB_CDC_RX_BUFSIZE) holds input */
    return XIAOTAI_OK;
}

static size_t backend_read(char *data, size_t size, uint32_t timeout_ms)
{
    const TickType_t began = xTaskGetTickCount(), wait = ticks(timeout_ms);
    for (;;) {
        size_t n = 0;
        if (tinyusb_cdcacm_read(ITF, (uint8_t *)data, size, &n) == ESP_OK && n) return n;
        const TickType_t spent = xTaskGetTickCount() - began;
        if (spent >= wait || xSemaphoreTake(s_rx_ready, wait - spent) != pdTRUE) return 0;
    }
}

static xiaotai_err_t backend_write(const char *data, size_t size, size_t *accepted)
{
    *accepted = 0;
    if (!tud_ready()) return XIAOTAI_FAIL;
    const TickType_t wait = ticks(XIAOTAI_CONSOLE_WRITE_TIMEOUT_MS);
    TickType_t progress = xTaskGetTickCount();
    for (;;) {
        const size_t n = tinyusb_cdcacm_write_queue(ITF, (const uint8_t *)data + *accepted, size - *accepted);
        (void)tinyusb_cdcacm_write_flush(ITF, 0);
        *accepted += n;
        if (*accepted == size) {
            atomic_store(&s_stalled, false);
            return XIAOTAI_OK;
        }
        if (n) {
            atomic_store(&s_stalled, false);
            progress = xTaskGetTickCount();
        } else if (atomic_load(&s_stalled) || xTaskGetTickCount() - progress >= wait) {
            atomic_store(&s_stalled, true);
            return XIAOTAI_ERR_TIMEOUT;
        }
        vTaskDelay(1);
    }
}

static xiaotai_err_t backend_flush(void)
{
    /* Log text still in stdio's buffer goes into the FIFO ahead of the
     * caller's bytes; the FIFO keeps the order, so nothing has to wait. */
    if (fflush(stdout) != 0) return XIAOTAI_FAIL;
    (void)tinyusb_cdcacm_write_flush(ITF, 0);
    return XIAOTAI_OK;
}

static bool backend_connected(void)
{
    return tud_ready();
}

static const xiaotai_console_backend_t s_backend = {
    .device = "usb-cdc", .open = backend_open, .read = backend_read, .write = backend_write,
    .flush = backend_flush, .connected = backend_connected,
};

/* ---- TinyUSB callbacks (TinyUSB task) ---- */
/* The flashing tool's reset as a USB-to-UART bridge wired to EN (RTS) and the
 * boot pin (DTR) would see it: RTS raised with DTR low arms; RTS falling then
 * restarts, into the download mode when DTR is high at that moment. A
 * terminal that opens with both lines high and closes with both low never
 * arms, so closing it does not restart the chip. */
static void on_line_state(int itf, cdcacm_event_t *event)
{
    (void)itf;
    if (!atomic_load(&s_active)) return;
    const bool dtr = event->line_state_changed_data.dtr, rts = event->line_state_changed_data.rts;
    if (!dtr && rts) s_armed = true;
    else if (s_armed && s_prev_rts && !rts) {
        s_armed = false;
#if CONFIG_IDF_TARGET_ESP32S31
        if (dtr) usb_cdc_download();
        else esp_restart();
#else
        /* No portable ROM-download sequence. Only honour a normal reset. */
        if (!dtr) esp_restart();
#endif
    } else if (!rts) s_armed = false;
    s_prev_rts = rts;
}

static void on_rx(int itf, cdcacm_event_t *event)
{
    (void)itf; (void)event;
    /* Pre-open bytes remain in the FIFO. Never signal during rollback. */
    if (atomic_load(&s_active)) xSemaphoreGive(s_rx_ready);
}

static void on_event(tinyusb_event_t *event, void *arg)
{
    (void)arg;
    if (event->id == TINYUSB_EVENT_ATTACHED || event->id == TINYUSB_EVENT_DETACHED) {
        s_armed = s_prev_rts = false;
        atomic_store(&s_stalled, false);
    }
}

/* Bind the existing FILE objects, shared by tasks, before other users open
 * files. IDF allocates the lowest available fd. tinyusb_console_init uses
 * three freopen calls and cannot undo a partial failure (a failed freopen
 * closes the FILE). Keep the streams intact and restore /dev/console on error. */
static esp_err_t bind_stdio(void)
{
    if (fflush(stdout) || fflush(stderr)) return ESP_FAIL;
    esp_err_t err = esp_vfs_tusb_cdc_register(ITF, NULL);
    if (err != ESP_OK) return err;
    for (int fd = STDIN_FILENO; fd <= STDERR_FILENO; ++fd) {
        const int flags = fd == STDIN_FILENO ? O_RDONLY : O_WRONLY;
        int actual = close(fd) == 0 ? open(VFS_TUSB_PATH_DEFAULT, flags) : -1;
        if (actual == fd) continue;
        if (actual >= 0) (void)close(actual);
        for (int i = 0; i < fd; ++i) (void)close(i);
        for (int i = 0; i <= fd; ++i) {
            int restored = open("/dev/console", i == STDIN_FILENO ? O_RDONLY : O_WRONLY);
            if (restored >= 0 && restored != i) (void)close(restored);
        }
        (void)esp_vfs_tusb_cdc_unregister(NULL);
        return ESP_FAIL;
    }
    return ESP_OK;
}

xiaotai_err_t usb_cdc_start(void)
{
    uint8_t mac[6];
    esp_err_t err = esp_read_mac(mac, ESP_MAC_BASE);
    if (err != ESP_OK) return err == ESP_ERR_NO_MEM ? XIAOTAI_ERR_NO_MEM : XIAOTAI_FAIL;
    snprintf(s_serial, sizeof(s_serial), "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    s_strings[2] = CONFIG_TINYUSB_DESC_PRODUCT_STRING;
    s_rx_ready = xSemaphoreCreateBinary();
    if (!s_rx_ready) return XIAOTAI_ERR_NO_MEM;
    s_armed = s_prev_rts = false;

    tinyusb_config_t usb = TINYUSB_DEFAULT_CONFIG(on_event);
    usb.descriptor.string = s_strings;
    usb.descriptor.string_count = sizeof(s_strings) / sizeof(s_strings[0]);
    err = tinyusb_driver_install(&usb);
    if (err != ESP_OK) goto release;
    const tinyusb_config_cdcacm_t acm = {
        .cdc_port = ITF, .callback_rx = on_rx, .callback_line_state_changed = on_line_state,
    };
    err = tinyusb_cdcacm_init(&acm);
    if (err != ESP_OK) {
        (void)tinyusb_driver_uninstall();
        goto release;
    }
    err = bind_stdio();
    if (err != ESP_OK) {
        /* Stop callback dispatch before freeing ACM state or its RX signal. */
        (void)tinyusb_driver_uninstall();
        (void)tinyusb_cdcacm_deinit(ITF);
        goto release;
    }
    xiaotai_console_set_backend(&s_backend);
    atomic_store(&s_active, true);
    return XIAOTAI_OK;

release:
    vSemaphoreDelete(s_rx_ready);
    s_rx_ready = NULL;
    return err == ESP_ERR_NO_MEM ? XIAOTAI_ERR_NO_MEM : XIAOTAI_FAIL;
}
