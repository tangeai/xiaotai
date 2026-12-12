#include <winsock2.h>
#include <iphlpapi.h>
#include <windows.h>
#include <wlanapi.h>
#include <stdio.h>
#include <string.h>
#include "desktop_wifi.h"

static GUID adapter;
static char joined[33];

static bool matches(HANDLE client, const GUID *id, const char *ssid)
{
    WLAN_CONNECTION_ATTRIBUTES *info = NULL;
    DWORD size = 0;
    if (WlanQueryInterface(client, id, wlan_intf_opcode_current_connection, NULL, &size, (PVOID *)&info, NULL) !=
        ERROR_SUCCESS)
        return false;
    const DOT11_SSID *current = &info->wlanAssociationAttributes.dot11Ssid;
    bool ok = info->isState == wlan_interface_state_connected && current->uSSIDLength == strlen(ssid) &&
              !memcmp(current->ucSSID, ssid, strlen(ssid));
    WlanFreeMemory(info);
    return ok;
}

bool desktop_wifi_join(const char *ssid, const char *password)
{
    if (!ssid || !password || !*ssid || strlen(ssid) > 32 || strlen(password) > 63) return false;
    /* Encode SSID as hex. Escape the key before building a temporary profile. */
    char hex[65] = {0}, key[384] = {0}, xml[2048];
    for (size_t i = 0; i < strlen(ssid); i++)
        snprintf(hex + 2 * i, 3, "%02X", (unsigned char)ssid[i]);
    for (const char *c = password; *c; c++) {
        char ch[] = {*c, 0};
        strcat(key, *c == '&' ? "&amp;" : *c == '<' ? "&lt;" : *c == '>' ? "&gt;" : ch);
    }
    snprintf(xml, sizeof(xml),
             "<WLANProfile xmlns=\"http://www.microsoft.com/networking/WLAN/profile/v1\">"
             "<name>XiaoTai-%s</name><SSIDConfig><SSID><hex>%s</hex></SSID></SSIDConfig>"
             "<connectionType>ESS</connectionType><connectionMode>manual</connectionMode>"
             "<MSM><security><authEncryption><authentication>%s</authentication><encryption>%s</encryption>"
             "<useOneX>false</useOneX></authEncryption>%s%s%s</security></MSM></WLANProfile>",
             hex, hex, *key ? "WPA2PSK" : "open", *key ? "AES" : "none",
             *key ? "<sharedKey><keyType>passPhrase</keyType><protected>false</protected><keyMaterial>" : "", key,
             *key ? "</keyMaterial></sharedKey>" : "");
    WCHAR profile[2048];
    int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, xml, -1, profile, 2048);
    SecureZeroMemory(key, sizeof(key));
    SecureZeroMemory(xml, sizeof(xml));
    HANDLE client = NULL;
    DWORD version = 0;
    PWLAN_INTERFACE_INFO_LIST list = NULL;
    bool ok = false;
    if (count && WlanOpenHandle(2, NULL, &version, &client) == ERROR_SUCCESS &&
        WlanEnumInterfaces(client, NULL, &list) == ERROR_SUCCESS && list->dwNumberOfItems) {
        GUID id = list->InterfaceInfo[0].InterfaceGuid;
        WLAN_CONNECTION_PARAMETERS params = {.wlanConnectionMode = wlan_connection_mode_temporary_profile,
                                             .strProfile = profile,
                                             .dot11BssType = dot11_BSS_type_infrastructure};
        if (!matches(client, &id, ssid) && WlanConnect(client, &id, &params, NULL) == ERROR_SUCCESS) {
            for (int n = 0; n < 40 && !ok; n++) {
                Sleep(200);
                ok = matches(client, &id, ssid);
            }
            if (ok) {
                adapter = id;
                strcpy(joined, ssid);
            }
        }
    }
    SecureZeroMemory(profile, sizeof(profile));
    if (list) WlanFreeMemory(list);
    if (client) WlanCloseHandle(client, NULL);
    return ok;
}

bool desktop_wifi_clear(void)
{
    HANDLE client = NULL;
    DWORD version = 0;
    if (!*joined || WlanOpenHandle(2, NULL, &version, &client) != ERROR_SUCCESS) return false;
    bool ok = matches(client, &adapter, joined) && WlanDisconnect(client, &adapter, NULL) == ERROR_SUCCESS;
    WlanCloseHandle(client, NULL);
    if (ok) memset(joined, 0, sizeof(joined));
    return ok;
}

void desktop_link_read(desktop_link_t *link)
{
    *link=(desktop_link_t){0};
    ULONG size=0;
    if (GetAdaptersInfo(NULL,&size)!=ERROR_BUFFER_OVERFLOW) return;
    IP_ADAPTER_INFO *list=malloc(size);
    if (!list) return;
    if (GetAdaptersInfo(list,&size)==NO_ERROR) {
        for (IP_ADAPTER_INFO *it=list;it;it=it->Next) {
            if (it->AddressLength!=6 || !strcmp(it->IpAddressList.IpAddress.String,"0.0.0.0")) continue;
            snprintf(link->ip,sizeof(link->ip),"%s",it->IpAddressList.IpAddress.String);
            const BYTE *v=it->Address;
            snprintf(link->mac,sizeof(link->mac),"%02X:%02X:%02X:%02X:%02X:%02X",v[0],v[1],v[2],v[3],v[4],v[5]);
            if (strcmp(it->GatewayList.IpAddress.String,"0.0.0.0")) break;
        }
    }
    free(list);
}
