// SPDX-License-Identifier: MIT
#include "live_network.h"
#include "internal.h"
#include "xiaotai/ui_contract.h"

#include <string.h>

_Static_assert(_Generic(&xiaotai_net_live_snapshot, xiaotai_live_snapshot_fn: 1, default: 0),
               "xiaotai_net_live_snapshot must match xiaotai_live_snapshot_fn");
_Static_assert(XIAOTAI_LIVE_SETUP_NAME_MAX == sizeof(((xiaotai_live_network_t *)0)->setup_name),
               "setup_name capacity mismatch");
_Static_assert(XIAOTAI_LIVE_SETUP_ADDRESS_MAX == sizeof(((xiaotai_live_network_t *)0)->setup_address),
               "setup_address capacity mismatch");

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
