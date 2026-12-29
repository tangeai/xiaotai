// SPDX-License-Identifier: MIT
#include "live_network.h"
#include "internal.h"
#include "xiaotai/ui_contract.h"

#include <string.h>

typedef xiaotai_err_t (*net_live_module_fn)(const char *, xiaotai_module_t *);

_Static_assert(_Generic(&xiaotai_net_live_snapshot, xiaotai_live_snapshot_fn: 1, default: 0),
               "xiaotai_net_live_snapshot must match xiaotai_live_snapshot_fn");
_Static_assert(_Generic(&xiaotai_net_live_module, net_live_module_fn: 1, default: 0),
               "xiaotai_net_live_module signature mismatch");
_Static_assert(XIAOTAI_LIVE_SETUP_NAME_MAX == sizeof(((xiaotai_live_network_t *)0)->setup_name),
               "setup_name capacity mismatch");
_Static_assert(XIAOTAI_LIVE_SETUP_ADDRESS_MAX == sizeof(((xiaotai_live_network_t *)0)->setup_address),
               "setup_address capacity mismatch");

#define NET_LIVE_URL_MAX 256U
/* Where firmware before 3.0 kept its network: "wifi_cfg" on every 2.x product.
 * The build names another namespace for a board that shipped before 2.x. */
#ifndef XIAOTAI_NET_LIVE_IMPORT_SPACE
#define XIAOTAI_NET_LIVE_IMPORT_SPACE "wifi_cfg"
#endif

static char s_live_discovery_url[NET_LIVE_URL_MAX];
static bool s_reprov_pending;
static int32_t s_reprov_req_id;

static bool ascii_ieq_prefix(const char *s, const char *prefix, size_t n)
{
    for (size_t i = 0U; i < n; ++i) {
        char a = s[i];
        char b = prefix[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

static xiaotai_err_t validate_discovery_url(const char *url, size_t *out_len)
{
    if (!url || url[0] == '\0') {
        *out_len = 0U;
        return XIAOTAI_OK;
    }
    const size_t len = strnlen(url, NET_LIVE_URL_MAX);
    if (len >= NET_LIVE_URL_MAX) return XIAOTAI_ERR_INVALID_SIZE;
    for (size_t i = 0U; i < len; ++i) {
        const unsigned char c = (unsigned char)url[i];
        if (c <= 0x20U || c >= 0x7FU) return XIAOTAI_ERR_INVALID_ARG;
    }
    size_t scheme_len = 0U;
    if (len > 7U && ascii_ieq_prefix(url, "http://", 7U)) {
        scheme_len = 7U;
    } else if (len > 8U && ascii_ieq_prefix(url, "https://", 8U)) {
        scheme_len = 8U;
    } else {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (url[scheme_len] == '\0' || url[scheme_len] == '/') return XIAOTAI_ERR_INVALID_ARG;
    *out_len = len;
    return XIAOTAI_OK;
}

static uint8_t map_provision_state(xiaotai_net_provision_state_t state)
{
    switch (state) {
    case XIAOTAI_NET_PROVISION_OPENING:
    case XIAOTAI_NET_PROVISION_OPEN:
        return (uint8_t)XIAOTAI_UI_SETUP_WAITING;
    case XIAOTAI_NET_PROVISION_VERIFYING:
        return (uint8_t)XIAOTAI_UI_SETUP_CONNECTING;
    case XIAOTAI_NET_PROVISION_REJECTED:
        return (uint8_t)XIAOTAI_UI_SETUP_REJECTED;
    case XIAOTAI_NET_PROVISION_STORING:
        return (uint8_t)XIAOTAI_UI_SETUP_SAVING;
    case XIAOTAI_NET_PROVISION_STORE_FAILED:
        return (uint8_t)XIAOTAI_UI_SETUP_SAVE_FAILED;
    case XIAOTAI_NET_PROVISION_DONE:
        return (uint8_t)XIAOTAI_UI_SETUP_DONE;
    case XIAOTAI_NET_PROVISION_CLOSED:
    case XIAOTAI_NET_PROVISION_CLOSING:
    default:
        return (uint8_t)XIAOTAI_UI_SETUP_OFF;
    }
}

static size_t utf8_seq_len(unsigned char lead)
{
    if (lead < 0x80U) return 1U;
    if ((lead & 0xE0U) == 0xC0U) return 2U;
    if ((lead & 0xF0U) == 0xE0U) return 3U;
    if ((lead & 0xF8U) == 0xF0U) return 4U;
    return 1U;
}

static void copy_utf8_bounded(char *dst, size_t dst_cap, const char *src, size_t src_cap)
{
    if (!dst || dst_cap == 0U) return;
    memset(dst, 0, dst_cap);
    if (!src || src_cap == 0U || dst_cap == 1U) return;

    const size_t max_len = dst_cap - 1U;
    const size_t len = strnlen(src, src_cap);
    size_t cut = len;
    if (len > max_len) {
        size_t pos = max_len;
        while (pos > 0U && ((unsigned char)src[pos - 1U] & 0xC0U) == 0x80U) {
            --pos;
        }
        if (pos > 0U) {
            const size_t lead_idx = pos - 1U;
            const size_t need = utf8_seq_len((unsigned char)src[lead_idx]);
            cut = (lead_idx + need > max_len) ? lead_idx : max_len;
        } else {
            cut = 0U;
        }
    }
    if (cut > 0U) {
        memcpy(dst, src, cut);
    }
    dst[cut] = '\0';
}

void net_live_project(const xiaotai_net_status_t *status,
                      const xiaotai_net_provision_status_t *provision,
                      xiaotai_live_network_t *out)
{
    if (!status || !provision || !out) return;

    xiaotai_live_network_t local = {0};
    const bool up = status->state == XIAOTAI_NET_UP;
    local.generation = up ? status->generation : 0U;
    local.up = up;
    local.ipv4 = up && status->ipv4 != 0U;
    local.held = status->state == XIAOTAI_NET_HELD;
    local.pending = status->control_pending;
    local.provisioning = map_provision_state(provision->state);
    if (status->state == XIAOTAI_NET_BLOCKED) {
        /* The two contracts share values. Range-check before narrowing. */
        const unsigned fault = (unsigned)status->prepare.fault;
        local.net_fault = fault <= XIAOTAI_NET_FAULT_ERROR ? (uint8_t)fault : XIAOTAI_LIVE_NET_FAULT_ERROR;
    }

    if (local.provisioning != (uint8_t)XIAOTAI_UI_SETUP_OFF) {
        copy_utf8_bounded(local.setup_name, sizeof(local.setup_name),
                          provision->ap_ssid, sizeof(provision->ap_ssid));
        copy_utf8_bounded(local.setup_address, sizeof(local.setup_address),
                          provision->url, sizeof(provision->url));
    }
    *out = local;
}

xiaotai_err_t xiaotai_net_live_snapshot(xiaotai_live_network_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;

    xiaotai_net_status_t status;
    xiaotai_net_provision_status_t provision;
    const xiaotai_err_t err = net_snapshot_try_read(&status, &provision);
    if (err != XIAOTAI_OK) return err;

    xiaotai_live_network_t local = {0};
    net_live_project(&status, &provision, &local);
    *out = local;
    return XIAOTAI_OK;
}

const char *net_live_discovery_url(void) { return s_live_discovery_url; }

static void on_net_up_emit_mac(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    xiaotai_net_status_t status = {0};
    if (event && event->data && event->size == sizeof(status)) {
        memcpy(&status, event->data, sizeof(status));
    } else {
        xiaotai_net_status(&status);
    }
    if (!status.mac_valid) return;
    const xiaotai_args_t args = {.value = (int32_t)(status.generation & 0x7FFFFFFFU)};
    (void)xiaotai_event_emit("net.live.mac", &args, status.mac, sizeof(status.mac));
}

static void emit_reprovision_done(int32_t req_id, xiaotai_err_t result)
{
    const xiaotai_args_t args = {.value = req_id};
    const int32_t code = (int32_t)result;
    if (xiaotai_event_emit("net.live.reprovision.done", &args, &code, sizeof(code)) != XIAOTAI_OK) {
        (void)xiaotai_event_emit_owner_terminal("net.live.reprovision.done", &args, &code, sizeof(code));
    }
}

static void on_net_state_event(const xiaotai_event_t *event, void *ctx)
{
    (void)event;
    (void)ctx;
    if (!s_reprov_pending) return;
    /* Always inspect the live status rather than event->data so an older queued
     * NET_STATE snapshot cannot prematurely satisfy a newly enqueued reprovision. */
    xiaotai_net_status_t status = {0};
    xiaotai_net_status(&status);
    if (status.control_pending) return;
    s_reprov_pending = false;
    const int32_t req_id = s_reprov_req_id;
    s_reprov_req_id = 0;
    xiaotai_err_t final_err = status.control_error;
    if (final_err == XIAOTAI_OK && xiaotai_net_has_saved_credentials()) {
        final_err = XIAOTAI_FAIL;
    }
    emit_reprovision_done(req_id, final_err);
}

static void on_live_reprovision_intent(const xiaotai_args_t *args, void *ctx)
{
    (void)ctx;
    const int32_t req_id = args ? args->value : 0;
    if (s_reprov_pending) {
        emit_reprovision_done(req_id, XIAOTAI_ERR_BUSY);
        return;
    }
    const xiaotai_err_t err = xiaotai_net_reprovision(true);
    if (err != XIAOTAI_OK) {
        emit_reprovision_done(req_id, err);
        return;
    }
    s_reprov_pending = true;
    s_reprov_req_id = req_id;
}

static xiaotai_err_t live_net_module_init(void)
{
    s_reprov_pending = false;
    s_reprov_req_id = 0;
    xiaotai_err_t err = xiaotai_engine_net_init();
    if (err != XIAOTAI_OK) return err;
    err = xiaotai_event_subscribe(XIAOTAI_EVENT_NET_UP, on_net_up_emit_mac, NULL);
    if (err != XIAOTAI_OK) return err;
    err = xiaotai_event_subscribe(XIAOTAI_EVENT_NET_STATE, on_net_state_event, NULL);
    if (err != XIAOTAI_OK) return err;
    return xiaotai_intent_handle_ex("net.live.reprovision", on_live_reprovision_intent, NULL,
                                    XIAOTAI_INTENT_LOCAL);
}

xiaotai_err_t xiaotai_net_live_module(const char *url, xiaotai_module_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_framework_active()) return XIAOTAI_ERR_INVALID_STATE;

    size_t url_len = 0U;
    const xiaotai_err_t url_err = validate_discovery_url(url, &url_len);
    if (url_err != XIAOTAI_OK) return url_err;

    const xiaotai_net_config_t live_config = {
        .space = "xiaotai_net",
        .import_space = XIAOTAI_NET_LIVE_IMPORT_SPACE,
#if (!defined(CONFIG_XIAOTAI_NET_PROVISION_PORTAL) || !CONFIG_XIAOTAI_NET_PROVISION_PORTAL) && \
    (!defined(CONFIG_XIAOTAI_NET_PROVISION_SERIAL) || !CONFIG_XIAOTAI_NET_PROVISION_SERIAL)
        .skip_history_update = true,
#endif
        .dns_fallback = net_product_dns() ? XIAOTAI_NET_DNS_FALLBACK_ALL_EMPTY : XIAOTAI_NET_DNS_FALLBACK_NEVER,
    };

    const xiaotai_err_t cfg_err = xiaotai_net_configure(&live_config);
    if (cfg_err != XIAOTAI_OK) return cfg_err;

    memset(s_live_discovery_url, 0, sizeof(s_live_discovery_url));
    if (url_len > 0U) {
        memcpy(s_live_discovery_url, url, url_len);
        s_live_discovery_url[url_len] = '\0';
    }

    const xiaotai_module_t module = {
        .name = "net",
        .needs = XIAOTAI_NEED_NETWORK,
        .init = live_net_module_init,
        .start = xiaotai_engine_net_start,
    };
    *out = module;
    return XIAOTAI_OK;
}
