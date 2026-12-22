/* Wi-Fi bootstrap and BLE provisioning for the Byle ACE86S.
 *
 * The Byle SDK owns the Wi-Fi transport and event callback. The product sends
 * STA and provisioning commands through that transport. Readiness comes from the
 * lwIP default netif having an IPv4 address. The product sequence stays the
 * same: provision, persist credentials, restart, join the AP, then binding.
 */
#include "xiaotai_network.h"
#include "xiaotai_handoff202.h"
#ifdef XIAOTAI_204D2
#include "xiaotai_net204d2.h"
#endif
#ifdef XIAOTAI_204D1
#include "xiaotai_handoff202.h"
#include "xiaotai_net_prompt.h"
#define NET204_STA(event, gen) X202(event, gen, wifi_get_sta_connect_state() == WIFI_STA_CONNECT_SUCC)
#else
#define NET204_STA(event, gen) ((void)0)
#endif

#include "byle_compat.h"
#include "byle_osal.h"
#include "xiaotai_app.h"
#include "xiaotai_log.h"
#include "xiaotai_net_port.h"
#include "xiaotai_storage.h"
#include "xiaotai_ui.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "os/os_api.h"
#include "wifi_connect.h"

/* Native BR28 BLE sends notifications on A042. */
extern int user_ble_tx_data(unsigned char *data, unsigned short length);

#define TAG "xiaotai_net"
#define WIFI_RETRIES 5U
#define STA_ATTEMPT_TIMEOUT_MS 10000U
#define PROVISION_WAIT_MS 300000U
#define RECONNECT_INTERVAL_MS 3000U
#define BLE_FRAME_MAX (8U + XIAOTAI_WIFI_SSID_MAX + XIAOTAI_WIFI_PASSWORD_MAX)
#define BLE_FRAGMENT_TIMEOUT_MS 2000U

static atomic_bool s_started;
static atomic_bool s_ready;
static atomic_bool s_provisioning;
static beken_mutex_t s_provision_lock;
static bool s_have_pending_wifi;
static xiaotai_wifi_credentials_t s_pending_wifi;
static unsigned char s_ble_frame[BLE_FRAME_MAX];
static unsigned s_ble_length;
/* One outstanding request. Only control_task consumes it. Disconnecting
 * resets the fragment buffer, not a complete request already handed off. */
static atomic_bool s_ble_clear_pending;
static uint32_t s_ble_last_rx_ms;

static void network_task(void *argument);

#ifndef XIAOTAI_204D2
static bool wait_link_ready(uint32_t timeout_ms)
{
    uint32_t waited = 0;
    while (waited < timeout_ms) {
        if (atomic_load(&s_provisioning)) return false;
        if (xiaotai_net_link_ready()) return true;
        os_time_dly(10);
        waited += 100U;
    }
    return xiaotai_net_link_ready();
}

#endif

static void mark_ready_once(void)
{
    if (atomic_load(&s_ready) || atomic_load(&s_provisioning)) return;
#ifndef XIAOTAI_204D2
    xiaotai_net_setup_dns();
#endif
    atomic_store(&s_ready, true);
    NET204_STA("net_ip", xiaotai_net_dhcp_generation());
    char ip[24] = {0};
    if (xiaotai_net_get_ip(ip, sizeof(ip)) != 0) strcpy(ip, "?");
    BK_LOGI(TAG, "state=dhcp ip=%s\n", ip);
}

/* The SDK command handler supplies the actual BLE payload. The mode-info APIs
 * on BR28 are stubs and cannot recover credentials from the Wi-Fi module. */
int xiaotai_network_submit_wifi(const unsigned char *data, unsigned length)
{
    if (!atomic_load(&s_provisioning) || data == NULL || length < 2U) return -1;
    unsigned ssid_length = data[0];
    if (ssid_length == 0U || ssid_length > XIAOTAI_WIFI_SSID_MAX ||
        ssid_length + 2U > length) return -1;
    unsigned password_length = data[ssid_length + 1U];
    if (password_length > XIAOTAI_WIFI_PASSWORD_MAX ||
        ssid_length + password_length + 2U != length) return -1;
    const unsigned char *password = data + ssid_length + 2U;
    if (memchr(data + 1, 0, ssid_length) || memchr(password, 0, password_length)) return -1;

    xiaotai_wifi_credentials_t credentials = {0};
    memcpy(credentials.ssid, data + 1, ssid_length);
    memcpy(credentials.password, password, password_length);
    if (!xiaotai_wifi_credentials_valid(&credentials)) return -1;
    if (rtos_lock_mutex(&s_provision_lock) != 0) return -1;
    if (s_have_pending_wifi) {
        rtos_unlock_mutex(&s_provision_lock);
        return -1;
    }
    s_pending_wifi = credentials;
    s_have_pending_wifi = true;
    rtos_unlock_mutex(&s_provision_lock);
    return 0;
}

void xiaotai_network_ble_reset(void)
{
    memset(s_ble_frame, 0, s_ble_length);
    s_ble_length = 0;
}

void xiaotai_network_ble_rx(const unsigned char *data, unsigned length)
{
    if (data == NULL || length == 0U) return;
    X202("ble_rx", length, s_ble_length);
    printf("[XBLE] ble rx bytes=%u buffered=%u\n", length, s_ble_length);
    uint32_t now = rtos_get_time();
    if (s_ble_length && now - s_ble_last_rx_ms >= BLE_FRAGMENT_TIMEOUT_MS) {
        X202("ble_timeout", s_ble_length, 0);
        printf("[XBLE] ble frame discarded reason=fragment_timeout\n");
        xiaotai_network_ble_reset();
    }
    s_ble_last_rx_ms = now;
    if (length > sizeof(s_ble_frame) - s_ble_length) {
        X202("ble_overflow", length, s_ble_length);
        printf("[XBLE] ble frame rejected reason=overflow\n");
        xiaotai_network_ble_reset();
        return;
    }
    memcpy(s_ble_frame + s_ble_length, data, length);
    s_ble_length += length;
    if ((s_ble_frame[0] != 0xAA && s_ble_frame[0] != 0x55) ||
        (s_ble_length >= 2U && (s_ble_frame[0] ^ s_ble_frame[1]) != 0xFF)) {
        X202("ble_header", s_ble_length, 0);
        printf("[XBLE] ble frame rejected reason=header\n");
        xiaotai_network_ble_reset();
        return;
    }
    if (s_ble_length < 3U) return;
    unsigned expected = s_ble_frame[2] + 4U;
    if (expected < 6U || expected > sizeof(s_ble_frame) || s_ble_length > expected) {
        X202("ble_length", expected, s_ble_length);
        printf("[XBLE] ble frame rejected reason=length expected=%u actual=%u\n",
                expected, s_ble_length);
        xiaotai_network_ble_reset();
        return;
    }
    if (s_ble_length < expected) return;
    unsigned sum = 0;
    for (unsigned index = 2U; index < expected; ++index) sum += s_ble_frame[index];
    unsigned cmd = ((unsigned)s_ble_frame[3] << 8) | s_ble_frame[4];
    if ((sum & 0xFFU) != 0U) {
        X202("ble_crc", cmd, (int)(sum & 0xffU));
        printf("[XBLE] ble frame rejected reason=checksum cmd=0x%04x\n", cmd);
    } else if (cmd == 0x3001U || cmd == 0x0E01U) {
        unsigned payload_size = expected - 6U;
        int rc = xiaotai_network_submit_wifi(s_ble_frame + 5U, payload_size);
        printf("[XBLE] ble provision cmd=0x%04x payload_bytes=%u queue_rc=%d\n",
                cmd, payload_size, rc);
#if XIAOTAI_BLE_BENCH
    } else if (cmd == 0x3006U) {
        if (expected != 6U) {
            X202("ble_size", cmd, expected);
        } else {
            bool duplicate = atomic_exchange(&s_ble_clear_pending, true);
            X202("ble_clear", cmd, duplicate);
            (void)duplicate;
        }
    } else if (cmd == 0x3007U) {
        /* Bench trigger: start an AI session without saying the wake word, so the
         * media path can be exercised from a BLE write. */
        X202("ble_ai", cmd, 0);
        int rc = xiaotai_app_request_ai_start();
        printf("[XBLE] ble cmd=0x3007 ai-start rc=%d\n", rc);
    } else if (cmd == 0x3008U) {
        int rc = xiaotai_app_request_ai_stop();
        printf("[XBLE] ble cmd=0x3008 ai-stop rc=%d\n", rc);
    } else if (cmd == 0x3009U) {
        byle_log_runtime_memory("ble_dump");
        printf("[XBLE] ble cmd=0x3009 dump-memory\n");
#endif
    } else {
        X202("ble_unknown", cmd, 0);
        printf("[XBLE] ble frame parsed cmd=0x%04x; ignored by provisioning\n", cmd);
    }
    xiaotai_network_ble_reset();
}

bool xiaotai_network_ble_clear_pending(void)
{
    return atomic_load(&s_ble_clear_pending);
}

int xiaotai_network_ble_clear_reply(unsigned char status)
{
    unsigned char reply[] = {0xaa, 0x55, 3, 0xb0, 6, status, 0};
    reply[6] = (unsigned char)(0U - (reply[2] + reply[3] + reply[4] + reply[5]));
    int rc = user_ble_tx_data(reply, sizeof(reply));
    atomic_store(&s_ble_clear_pending, false);
    return rc;
}

static void notify_provisioning(bool success)
{
    unsigned char frame[] = {0xAA, 0x55, 3, 0xB0, 0x03, success ? 1 : 2, 0};
    frame[6] = (unsigned char)(0U - (frame[2] + frame[3] + frame[4] + frame[5]));
    int rc = user_ble_tx_data(frame, sizeof(frame));
    BK_LOGI(TAG, "ble result success=%u notify_rc=%d\n", (unsigned)success, rc);
}

static bool read_pending_wifi(xiaotai_wifi_credentials_t *credentials)
{
    if (rtos_lock_mutex(&s_provision_lock) != 0) return false;
    bool pending = s_have_pending_wifi;
    if (pending) *credentials = s_pending_wifi;
    rtos_unlock_mutex(&s_provision_lock);
    return pending;
}

static bool save_and_verify_wifi(const xiaotai_wifi_credentials_t *credentials)
{
    xiaotai_wifi_credentials_t saved = {0};
    return xiaotai_storage_save_wifi(credentials) == 0 &&
           xiaotai_storage_load_wifi(&saved) == 0 &&
           strcmp(saved.ssid, credentials->ssid) == 0 &&
           strcmp(saved.password, credentials->password) == 0;
}

static bool finish_provisioning(const xiaotai_wifi_credentials_t *credentials)
{
    unsigned previous_dhcp = xiaotai_net_dhcp_generation();
    xiaotai_net_join_wifi(credentials->ssid, credentials->password);
    BK_LOGI(TAG, "provisioning awaiting new DHCP baseline=%u\n", previous_dhcp);
    for (unsigned waited = 0; waited < STA_ATTEMPT_TIMEOUT_MS; waited += 100U) {
        if (xiaotai_net_dhcp_generation() != previous_dhcp &&
#ifdef XIAOTAI_204D2
            xiaotai_net_ip_current() &&
            wifi_get_sta_connect_state() == WIFI_STA_CONNECT_SUCC &&
#endif
            xiaotai_net_link_ready()) {
            if (!save_and_verify_wifi(credentials)) {
                BK_LOGE(TAG, "Wi-Fi credential write/readback failed; staying in provisioning\n");
                return false;
            }
            return true;
        }
        os_time_dly(10);
    }
    BK_LOGW(TAG, "no new DHCP for submitted credentials; staying in provisioning\n");
    return false;
}

static void provisioning_loop(void)
{
    atomic_store(&s_provisioning, true);
    atomic_store(&s_ready, false);
    NET204_STA("net_setup", xiaotai_net_dhcp_generation());
    xiaotai_ui_show_network_setup("BLE:byle_app");
    for (;;) {
        BK_LOGI(TAG, "state=prov transport=br28-ble; awaiting credentials\n");
        for (unsigned waited = 0; waited < PROVISION_WAIT_MS; waited += 100U) {
            xiaotai_wifi_credentials_t credentials;
            if (read_pending_wifi(&credentials)) {
                NET204_STA("net_ble", xiaotai_net_dhcp_generation());
                if (finish_provisioning(&credentials)) {
                    NET204_STA("net_saved", xiaotai_net_dhcp_generation());
                    notify_provisioning(true);
                    BK_LOGI(TAG, "state=provisioned storage_verified=1 restart=1\n");
                    os_time_dly(100);
                    cpu_reset();
                    return;
                }
                if (rtos_lock_mutex(&s_provision_lock) == 0) {
                    memset(&s_pending_wifi, 0, sizeof(s_pending_wifi));
                    s_have_pending_wifi = false;
                    rtos_unlock_mutex(&s_provision_lock);
                }
                notify_provisioning(false);
#ifdef XIAOTAI_204D1
                NET204_STA("net_failed", xiaotai_net_dhcp_generation());
                xiaotai_net_setup_failed();
#endif
                break;
            }
            os_time_dly(10);
        }
    }
}

#ifdef XIAOTAI_204D2
static void follow_module(const xiaotai_wifi_credentials_t *credentials, bool saved)
{
    uint32_t begin = rtos_get_time(), last = 0;
    unsigned requests = 0;
    bool was_online = false;
    int prior = -1;
    for (;;) {
        bool setup = atomic_load(&s_provisioning);
        bool associated = wifi_get_sta_connect_state() == WIFI_STA_CONNECT_SUCC;
        bool ip = xiaotai_net_ip_current();
        bool ready = atomic_load(&s_ready);
        int flags = associated | (ip << 1);
        if (flags != prior) {
            X202("net_link", xiaotai_net_dhcp_generation(), flags);
            prior = flags;
        }
        if (ready && (!associated || !ip)) {
            atomic_store(&s_ready, false);
            if (!associated) xiaotai_net_lost();
            NET204_STA("net_lost", xiaotai_net_dhcp_generation());
            begin = rtos_get_time();
            requests = 0;
            last = 0;
        }
        uint32_t elapsed = rtos_get_time() - begin;
        switch (join204(elapsed, associated, ip, saved, requests, last, setup)) {
        case JOIN_READY:
            if (!ready) {
                was_online = true;
                X202("net_join", requests, (int)elapsed);
                mark_ready_once();
            }
            break;
        case JOIN_SETUP:
            /* A long router outage must not trap an already provisioned
             * device in a BLE-only loop. Manual setup still wins. */
            if (was_online && !setup) {
                if (elapsed >= 60000U) {
                    begin = rtos_get_time();
                    last = requests = 0;
                }
                break;
            }
            provisioning_loop();
            return;
        case JOIN_SAVED:
            if (!atomic_load(&s_provisioning) &&
                wifi_get_sta_connect_state() != WIFI_STA_CONNECT_SUCC) {
                last = elapsed;
                ++requests;
                NET204_STA("net_try", requests);
                xiaotai_net_join_wifi(credentials->ssid, credentials->password);
            }
            break;
        default:
            break;
        }
        os_time_dly(ready ? 50 : 10);
    }
}
#endif

static void network_task(void *argument)
{
    (void)argument;
    xiaotai_wifi_credentials_t credentials = {0};
    int loaded = xiaotai_storage_load_wifi(&credentials);
#ifdef XIAOTAI_204D1
    X202("net_cfg", 0, loaded);
#endif
#ifdef XIAOTAI_204D2
    follow_module(&credentials, loaded == 0);
#else
    if (loaded != 0) {
        BK_LOGI(TAG, "boot credentials=unavailable\n");
        provisioning_loop();
        return;
    }
    BK_LOGI(TAG, "boot credentials=verified\n");

    for (unsigned attempt = 1;
         attempt <= WIFI_RETRIES && !atomic_load(&s_provisioning) &&
         !xiaotai_net_link_ready();
         ++attempt) {
        xiaotai_net_join_wifi(credentials.ssid, credentials.password);
        NET204_STA("net_try", attempt);
        if (wait_link_ready(STA_ATTEMPT_TIMEOUT_MS)) break;
        NET204_STA("net_timeout", attempt);
        BK_LOGW(TAG, "sta attempt %u/%u failed\n", attempt, WIFI_RETRIES);
    }

    if (atomic_load(&s_provisioning) || !xiaotai_net_link_ready()) {
        provisioning_loop();
        return;
    }
    mark_ready_once();

    /* Runtime reconnect: poll the netif and retry the saved credentials. */
    for (;;) {
        os_time_dly(100);
        if (atomic_load(&s_provisioning)) {
            provisioning_loop();
            return;
        }
        if (!xiaotai_net_link_ready()) {
            if (atomic_exchange(&s_ready, false)) {
                NET204_STA("net_lost", xiaotai_net_dhcp_generation());
                BK_LOGW(TAG, "state=disconnected\n");
            }
            BK_LOGW(TAG, "reconnect attempt\n");
            xiaotai_net_join_wifi(credentials.ssid, credentials.password);
            os_time_dly(RECONNECT_INTERVAL_MS / 10U);
        } else if (!atomic_load(&s_ready)) {
            mark_ready_once();
        }
    }
#endif
}

int xiaotai_network_start(void)
{
    if (atomic_exchange(&s_started, true)) return 0;
    int rc = rtos_init_mutex(&s_provision_lock);
    if (rc != 0) {
        atomic_store(&s_started, false);
        return rc;
    }
    rc = rtos_create_thread(NULL, 5, "xiaotai_network", network_task, 4096, NULL);
    if (rc != 0) {
        BK_LOGE(TAG, "network task create failed rc=%d\n", rc);
        rtos_deinit_mutex(&s_provision_lock);
        atomic_store(&s_started, false);
        return rc;
    }
    return 0;
}

bool xiaotai_network_ready(void)
{
    return atomic_load(&s_ready) && !atomic_load(&s_provisioning);
}

bool xiaotai_network_provisioning(void)
{
    return atomic_load(&s_provisioning);
}

int xiaotai_network_get_ip(char *address, size_t capacity)
{
    return xiaotai_net_get_ip(address, capacity);
}

int xiaotai_network_enter_provisioning(void)
{
    if (!atomic_load(&s_started)) return -1;
    atomic_store(&s_provisioning, true);
    atomic_store(&s_ready, false);
    return 0;
}
