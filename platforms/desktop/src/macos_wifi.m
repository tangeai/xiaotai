#import <CoreWLAN/CoreWLAN.h>
#include "desktop_wifi.h"
#include <string.h>

static char joined[33];

bool desktop_wifi_join(const char *ssid, const char *password)
{
    @autoreleasepool {
        CWInterface *iface = [[CWWiFiClient sharedWiFiClient] interface];
        if (!iface || !iface.powerOn) return false;
        NSData *target = [NSData dataWithBytes:ssid length:strlen(ssid)];
        if ([iface.ssidData isEqualToData:target]) return false;
        NSString *pass = *password ? [NSString stringWithUTF8String:password] : nil;
        if (*password && !pass) return false;
        for (CWNetwork *network in [iface scanForNetworksWithSSID:target error:NULL]) {
            if (![network.ssidData isEqualToData:target]) continue;
            if ([iface associateToNetwork:network password:pass error:NULL]) {
                strlcpy(joined, ssid, sizeof(joined));
                return true;
            }
        }
        return false;
    }
}

bool desktop_wifi_clear(void)
{
    @autoreleasepool {
        CWInterface *iface = [[CWWiFiClient sharedWiFiClient] interface];
        if (!*joined || ![iface.ssidData isEqualToData:[NSData dataWithBytes:joined length:strlen(joined)]])
            return false;
        [iface disassociate];
        memset(joined, 0, sizeof(joined));
        return true;
    }
}
