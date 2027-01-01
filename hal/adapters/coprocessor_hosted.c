// SPDX-License-Identifier: MIT
#include "xiaotai/drivers/coprocessor_hosted.h"
#include "xiaotai/hal.h"

#include <stdio.h>
#include <string.h>

#include "xiaotai/port/coprocessor.h"
#include "xiaotai/port/err.h"
#include "xiaotai/port/log.h"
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
    uint32_t chip;
    const xiaotai_coprocessor_ops_t *ops;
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

extern const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id);

static xiaotai_err_t discover(const xiaotai_coprocessor_ops_t **out)
{
    const xiaotai_chip_cap_t *api = xiaotai_chip_query(XIAOTAI_CHIP_DISCOVERY);
    if (!api) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (api->struct_size < sizeof(*api)) return XIAOTAI_ERR_INVALID_SIZE;
    if (api->id != XIAOTAI_CHIP_DISCOVERY || api->major != XIAOTAI_CHIP_API_VERSION_MAJOR ||
        api->minor < 8) return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_COPROCESSOR);
    if (!cap) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (cap->struct_size < sizeof(*cap)) return XIAOTAI_ERR_INVALID_SIZE;
    if (cap->id != XIAOTAI_CHIP_COPROCESSOR || cap->major != XIAOTAI_COPROCESSOR_API_VERSION_MAJOR ||
        !(cap->features & XIAOTAI_COPROCESSOR_IDENTITY) || !cap->limit || !cap->ops)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    if (cap->ops_size < sizeof(**out)) return XIAOTAI_ERR_INVALID_SIZE;
    const xiaotai_coprocessor_ops_t *ops = cap->ops;
    if (!ops->wait_ready || !ops->identify) return XIAOTAI_ERR_NOT_SUPPORTED;
    *out = ops;
    return XIAOTAI_OK;
}

static xiaotai_err_t identify(hosted_t *h, xiaotai_coprocessor_info_t *info)
{
    _Static_assert(sizeof(info->project) == sizeof(info->version) &&
                   sizeof(info->project) == sizeof(info->platform) &&
                   sizeof(info->project) == sizeof(info->protocol),
                   "coprocessor identity uses one capacity for all text fields");
    memset(info, 0, sizeof(*info));
    xiaotai_coprocessor_identity_t id = {
        sizeof(id), sizeof(info->project), info->project, info->version, info->platform, info->protocol, {0}
    };
    xiaotai_err_t err = h->ops->identify(&id);
    if (err != XIAOTAI_OK) {
        if (err == XIAOTAI_ERR_INVALID_STATE) h->linked = false;
        XIAOTAI_LOGW(HOSTED_LOG_TAG, "failed to read coprocessor identity (err=0x%x, expected protocol %s)",
                     (unsigned)err, EXPECTED_PROTOCOL_VERSION);
        return err;
    }
    hex(info->elf_sha256, sizeof(info->elf_sha256), id.elf_sha256, sizeof(id.elf_sha256));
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
        h->last_error = h->ops->wait_ready(timeout, &h->chip);
        if (h->last_error != XIAOTAI_OK) {
            stage(progress, ctx, XIAOTAI_NETWORK_NO_LINK, 0);
            return h->last_error;
        }
        h->linked = true;
        h->link_ms = (uint32_t)((xiaotai_time_us() - began) / 1000);
    }
    xiaotai_coprocessor_info_t info;
    h->last_error = identify(h, &info);
    if (h->last_error != XIAOTAI_OK) {
        stage(progress, ctx, h->linked ? XIAOTAI_NETWORK_UNSUPPORTED : XIAOTAI_NETWORK_NO_LINK, 0);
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
        if (err != XIAOTAI_OK) return XIAOTAI_ERR_NOT_FOUND;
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
    hosted_t *h = &s_hosted;
    memset(h, 0, sizeof(*h));
    xiaotai_err_t err = discover(&h->ops);
    if (err) return err;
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
