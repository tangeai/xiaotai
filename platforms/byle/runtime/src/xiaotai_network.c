/* Wi-Fi bootstrap and BLE provisioning for the Byle ACE86S.
 *
 * The Byle SDK owns the Wi-Fi event callback (it initializes lwIP on DHCP);
 * this module must not replace it. Readiness is therefore derived from the
 * lwIP default netif having an IPv4 address. The product sequence stays the
 * same: provision, persist credentials, restart, join the AP, then binding.
 */
#include "xiaotai_network.h"

#include "byle_compat.h"
#include "xiaotai_log.h"
#include "xiaotai_net_port.h"
#include "xiaotai_storage.h"
#include "xiaotai_ui.h"

#include <stdatomic.h>
#include <string.h>

#include "os/os_api.h"
#include "wifi_connect.h"

#define TAG "xiaotai_net"
#define WIFI_RETRIES 5U
#define STA_ATTEMPT_TIMEOUT_MS 10000U
#define AUTO_CONNECT_WAIT_MS 8000U
#define PROVISION_WAIT_MS 600000U
#define RECONNECT_INTERVAL_MS 3000U

static atomic_bool s_started;
static atomic_bool s_ready;
static atomic_bool s_provisioning;

static void network_task(void *argument);

static bool wait_link_ready(uint32_t timeout_ms)
{
    uint32_t waited = 0;
    while (waited < timeout_ms) {
        if (xiaotai_net_link_ready()) return true;
        os_time_dly(10);
        waited += 100U;
    }
    return xiaotai_net_link_ready();
}

static void mark_ready_once(void)
{
    if (atomic_exchange(&s_ready, true)) return;
    xiaotai_net_setup_dns();
    char ip[24] = {0};
    if (xiaotai_net_get_ip(ip, sizeof(ip)) != 0) strcpy(ip, "?");
    BK_LOGI(TAG, "state=dhcp ip=%s\n", ip);
}

/* The Byle wifi_connect shim returns empty stubs for the stored-info getters
 * (wifi_get_mode_stored_info/cur_info), so the module is the only owner of the
 * Wi-Fi profile. Treat persistence as best effort: when the SSID is not
 * readable we keep running on the module's live link instead of rebooting. */
static bool save_provisioned_credentials(void)
{
    struct wifi_mode_info info = {0};
    if (wifi_get_mode_stored_info(&info) != 0) {
        wifi_get_mode_cur_info(&info);
    }
    if (info.ssid == NULL || info.ssid[0] == '\0') {
        BK_LOGW(TAG, "provisioned SSID unavailable; module keeps its own copy\n");
        return false;
    }
    xiaotai_wifi_credentials_t credentials = {0};
    size_t ssid_length = strlen(info.ssid);
    if (ssid_length > XIAOTAI_WIFI_SSID_MAX) ssid_length = XIAOTAI_WIFI_SSID_MAX;
    memcpy(credentials.ssid, info.ssid, ssid_length);
    credentials.ssid[ssid_length] = '\0';
    if (info.pwd != NULL) {
        size_t pwd_length = strlen(info.pwd);
        if (pwd_length > XIAOTAI_WIFI_PASSWORD_MAX) {
            pwd_length = XIAOTAI_WIFI_PASSWORD_MAX;
        }
        memcpy(credentials.password, info.pwd, pwd_length);
        credentials.password[pwd_length] = '\0';
    }
    if (xiaotai_storage_save_wifi(&credentials) == 0) {
        BK_LOGI(TAG, "provisioned credentials saved ssid=%s\n", credentials.ssid);
        return true;
    }
    BK_LOGE(TAG, "failed to persist provisioned credentials\n");
    return false;
}

static int start_sta(const xiaotai_wifi_credentials_t *credentials)
{
    if (credentials == NULL) return -1;
    BK_LOGI(TAG, "state=sta ssid=%s\n", credentials->ssid);
    return wifi_enter_sta_mode((char *)credentials->ssid,
                               (char *)credentials->password);
}

static int start_provisioning(void)
{
    if (atomic_exchange(&s_provisioning, true)) return 0;
    atomic_store(&s_ready, false);
    BK_LOGI(TAG, "state=prov transport=ble\n");
    xiaotai_ui_show_network_setup("BLE:byle_app");
    int rc = lnWIFI_ble_net_mode();
    if (rc != 0) {
        BK_LOGE(TAG, "ble provisioning start failed rc=%d\n", rc);
        atomic_store(&s_provisioning, false);
        return rc;
    }
    return 0;
}

static void provisioning_loop(void)
{
    (void)start_provisioning();
    for (;;) {
        if (wait_link_ready(PROVISION_WAIT_MS)) {
            atomic_store(&s_provisioning, false);
            mark_ready_once();
            if (save_provisioned_credentials()) {
                BK_LOGI(TAG, "state=provisioned restart=1\n");
                os_time_dly(100);
                cpu_reset();
            }
            /* The module already joined the AP; keep this session instead of
             * rebooting into a profile the host cannot re-drive. */
            BK_LOGI(TAG, "state=provisioned restart=0 (module-owned profile)\n");
            return;
        }
        BK_LOGW(TAG, "provisioning still waiting for link\n");
    }
}

static void network_task(void *argument)
{
    (void)argument;
    xiaotai_wifi_credentials_t credentials = {0};
    bool have_credentials = xiaotai_storage_load_wifi(&credentials) == 0;

    if (!have_credentials && wait_link_ready(AUTO_CONNECT_WAIT_MS)) {
        /* The module persists the profile after BLE provisioning and rejoins
         * by itself; the host only needs to observe the link. */
        mark_ready_once();
    } else {
        if (have_credentials) {
            for (unsigned attempt = 1;
                 attempt <= WIFI_RETRIES && !xiaotai_net_link_ready();
                 ++attempt) {
                int rc = start_sta(&credentials);
                if (rc != 0) {
                    BK_LOGW(TAG, "sta start failed attempt=%u rc=%d\n", attempt, rc);
                }
                if (wait_link_ready(STA_ATTEMPT_TIMEOUT_MS)) break;
                BK_LOGW(TAG, "sta attempt %u/%u failed\n", attempt, WIFI_RETRIES);
                (void)wifi_off();
                (void)wifi_on();
            }
        }

        if (!xiaotai_net_link_ready()) {
            provisioning_loop();
            if (!xiaotai_net_link_ready()) return;
        }
        mark_ready_once();
    }

    /* Runtime reconnect: the module owns re-association. Only the saved
     * profile path can be re-driven from the host. */
    for (;;) {
        os_time_dly(100);
        if (!xiaotai_net_link_ready()) {
            if (atomic_exchange(&s_ready, false)) {
                BK_LOGW(TAG, "state=disconnected\n");
            }
            if (have_credentials) {
                BK_LOGW(TAG, "reconnect attempt\n");
                (void)start_sta(&credentials);
            }
            os_time_dly(RECONNECT_INTERVAL_MS / 10U);
        } else if (!atomic_load(&s_ready)) {
            mark_ready_once();
        }
    }
}

int xiaotai_network_start(void)
{
    if (atomic_exchange(&s_started, true)) return 0;
    (void)wifi_on();
    int rc = rtos_create_thread(NULL, 5, "xiaotai_network", network_task,
                                4096, NULL);
    if (rc != 0) {
        BK_LOGE(TAG, "network task create failed rc=%d\n", rc);
        atomic_store(&s_started, false);
        return rc;
    }
    return 0;
}

bool xiaotai_network_ready(void)
{
    return atomic_load(&s_ready);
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
    atomic_store(&s_ready, false);
    (void)wifi_off();
    return start_provisioning();
}
