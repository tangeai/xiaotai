// SPDX-License-Identifier: MIT
/* ESP-IDF: xiaotai/drivers/coprocessor_hosted.h on ESP-Hosted 3.0.7. Hosted
 * brings the link up by itself at boot (coprocessor reset, bus handshake);
 * prepare() waits for that and then asks the coprocessor who it is. The
 * application descriptor comes from Req_AppGetDesc, which the overlay patch
 * esp-hosted-3.0.7-app-desc.patch adds: pristine 3.0.7 synthesizes it from
 * the protocol version and leaves the project empty, which is no identity. */
#include "xiaotai/drivers/coprocessor_hosted.h"

#include <stdio.h>
#include <string.h>

#include "eh_host_core.h"
#include "eh_host_mcu_transport_init_event.h"
#include "eh_host_sys.h"
#include "esp_err.h"
#include "esp_log.h"
#include "xiaotai/port/os.h"

#define LINK_TIMEOUT_MS 10000U
#define HOSTED_LOG_TAG "xiaotai_hosted"
#ifdef XIAOTAI_COPROCESSOR_PROTOCOL_VERSION
#define EXPECTED_PROTOCOL_VERSION XIAOTAI_COPROCESSOR_PROTOCOL_VERSION
#else
#define EXPECTED_PROTOCOL_VERSION "unspecified"
#endif

typedef struct {
    xiaotai_network_t part;
    xiaotai_network_wifi_t wifi;
    xiaotai_coprocessor_hosted_config_t config;
    xiaotai_coprocessor_info_t info;
    bool linked, identified;
    uint16_t chip;
    uint32_t prepares, link_ms;
    xiaotai_err_t last_error;
} hosted_t;

static hosted_t s_hosted;
static bool s_created;

static void stage(xiaotai_network_progress_fn_t progress, void *ctx, xiaotai_network_stage_t s, uint8_t percent)
{
    if (progress) progress(s, percent, ctx);
}

static void hex(char *out, size_t capacity, const uint8_t *bytes, size_t count)
{
    static const char digits[] = "0123456789abcdef";
    size_t n = 0;
    for (size_t i = 0; i < count && n + 2 < capacity; ++i) {
        out[n++] = digits[bytes[i] >> 4];
        out[n++] = digits[bytes[i] & 15];
    }
    out[n] = '\0';
}

static void copy_text(char *out, size_t capacity, const char *text, size_t text_capacity)
{
    size_t n = 0;
    while (n < text_capacity && text[n] && n + 1 < capacity) {
        out[n] = text[n];
        ++n;
    }
    out[n] = '\0';
}

/* Reads the identity from the coprocessor (remote calls). */
static xiaotai_err_t identify(hosted_t *h, xiaotai_coprocessor_info_t *info)
{
    memset(info, 0, sizeof(*info));
    eh_host_coprocessor_fwver_t protocol = {0};
    esp_err_t err = eh_host_sys_get_cp_fw_version(&protocol);
    if (err != ESP_OK) {
        ESP_LOGW(HOSTED_LOG_TAG, "failed to read coprocessor fw version (err=0x%x, expected protocol %s)",
                 (unsigned)err, EXPECTED_PROTOCOL_VERSION);
        return XIAOTAI_FAIL;
    }
    snprintf(info->protocol, sizeof(info->protocol), "%u.%u.%u", (unsigned)protocol.major1,
             (unsigned)protocol.minor1, (unsigned)protocol.patch1);
    esp_hosted_app_desc_t app = {0};
    err = eh_host_sys_get_cp_app_desc(&app);
    if (err != ESP_OK) {
        ESP_LOGW(HOSTED_LOG_TAG, "failed to read coprocessor app desc (err=0x%x, got protocol %s, expected protocol %s)",
                 (unsigned)err, info->protocol, EXPECTED_PROTOCOL_VERSION);
        return XIAOTAI_FAIL;
    }
    if (!app.project_name[0] || !app.version[0]) {
        ESP_LOGW(HOSTED_LOG_TAG, "empty coprocessor app desc (got protocol %s, expected protocol %s)",
                 info->protocol, EXPECTED_PROTOCOL_VERSION);
        return XIAOTAI_ERR_NOT_FOUND;
    }
    copy_text(info->project, sizeof(info->project), app.project_name, sizeof(app.project_name));
    copy_text(info->version, sizeof(info->version), app.version, sizeof(app.version));
    copy_text(info->platform, sizeof(info->platform), app.idf_ver, sizeof(app.idf_ver));
    hex(info->elf_sha256, sizeof(info->elf_sha256), app.app_elf_sha256, sizeof(app.app_elf_sha256));
    (void)h;
    return XIAOTAI_OK;
}

static xiaotai_err_t prepare(void *self, bool manual_retry, xiaotai_network_progress_fn_t progress, void *ctx)
{
    (void)manual_retry;
    hosted_t *h = self;
    ++h->prepares;
    stage(progress, ctx, XIAOTAI_NETWORK_CHECKING, 0);
    const uint32_t timeout = h->config.link_timeout_ms ? h->config.link_timeout_ms : LINK_TIMEOUT_MS;
    const int64_t began = xiaotai_time_us();
    if (!h->linked) {
        if (eh_host_wait_auto_init_ready(timeout) != 0) {
            h->last_error = XIAOTAI_ERR_TIMEOUT;
            stage(progress, ctx, XIAOTAI_NETWORK_NO_LINK, 0);
            return h->last_error;
        }
        h->linked = true;
        h->link_ms = (uint32_t)((xiaotai_time_us() - began) / 1000);
        h->chip = eh_host_mcu_transport_get_chip_id();
    }
    xiaotai_coprocessor_info_t info;
    h->last_error = identify(h, &info);
    if (h->last_error != XIAOTAI_OK) {
        /* The link answers but the firmware gives no identity this part can
         * work with (no application descriptor). */
        stage(progress, ctx, XIAOTAI_NETWORK_UNSUPPORTED, 0);
        return h->last_error;
    }
    h->info = info;
    h->identified = true;
    stage(progress, ctx, XIAOTAI_NETWORK_READY, 100);
    return XIAOTAI_OK;
}

static xiaotai_err_t coprocessor_info(void *self, bool live, xiaotai_coprocessor_info_t *info)
{
    hosted_t *h = self;
    if (!info) return XIAOTAI_ERR_INVALID_ARG;
    if (live) {
        if (!h->linked) return XIAOTAI_ERR_NOT_FOUND;
        xiaotai_coprocessor_info_t fresh;
        const xiaotai_err_t err = identify(h, &fresh);
        if (err != XIAOTAI_OK) return err == XIAOTAI_ERR_NOT_FOUND ? err : XIAOTAI_ERR_NOT_FOUND;
        h->info = fresh;
        h->identified = true;
    }
    if (!h->identified) return XIAOTAI_ERR_NOT_FOUND;
    *info = h->info;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_coprocessor_hosted_create(const xiaotai_coprocessor_hosted_config_t *config,
                                                const xiaotai_network_t **network)
{
    if (!config || !network) return XIAOTAI_ERR_INVALID_ARG;
    if (s_created) return XIAOTAI_ERR_INVALID_STATE;
    /* ESP-Hosted's Wi-Fi feature prints the network's name at info with every
     * station configuration and disconnect; it stays off the serial line
     * (the port's log policy keeps it there, port/esp-idf/log.c). */
    esp_log_level_set("eh_wifi", ESP_LOG_WARN);
    hosted_t *h = &s_hosted;
    memset(h, 0, sizeof(*h));
    h->config = *config;
    h->wifi.tx_buffers_on_demand = config->tx_buffers_on_demand;
    h->part = (xiaotai_network_t){
        .desc = {.kind = XIAOTAI_NETWORK_WIFI_COPROCESSOR, .provisioning = config->provisioning},
        .driver_config = &h->wifi,
        .prepare = prepare,
        .coprocessor_info = coprocessor_info,
        .self = h,
    };
    s_created = true;
    *network = &h->part;
    return XIAOTAI_OK;
}

void xiaotai_coprocessor_hosted_report(const xiaotai_network_t *network, xiaotai_hal_write_fn_t write, void *ctx)
{
    if (!network || !write) return;
    const hosted_t *h = network->self;
    char line[320];
    if (!h->linked) {
        snprintf(line, sizeof(line), "coprocessor via esp-hosted: no link (prepares %u, last 0x%x)",
                 (unsigned)h->prepares, (unsigned)h->last_error);
    } else if (!h->identified) {
        snprintf(line, sizeof(line),
                 "coprocessor via esp-hosted: link in %u ms, chip 0x%x, no identity (last 0x%x, expected protocol %s)",
                 (unsigned)h->link_ms, (unsigned)h->chip, (unsigned)h->last_error, EXPECTED_PROTOCOL_VERSION);
    } else {
        snprintf(line, sizeof(line),
                 "coprocessor via esp-hosted: link in %u ms, chip 0x%x, %s %s (sdk %s, protocol %s, elf %.16s)",
                 (unsigned)h->link_ms, (unsigned)h->chip, h->info.project, h->info.version, h->info.platform,
                 h->info.protocol, h->info.elf_sha256);
    }
    write(ctx, line);
}
