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

#include <ifaddrs.h>
#include <net/if_dl.h>
#include <net/if.h>
#include <arpa/inet.h>

void desktop_link_read(desktop_link_t *link)
{
    *link=(desktop_link_t){0};
    @autoreleasepool {
        struct ifaddrs *all=NULL;
        if (getifaddrs(&all)) return;
        CWInterface *wifi=[[CWWiFiClient sharedWiFiClient] interface];
        const char *wireless=wifi.interfaceName.UTF8String;
        const char *name=NULL;
        for (struct ifaddrs *p=all;p;p=p->ifa_next) {
            if (!p->ifa_addr || p->ifa_addr->sa_family!=AF_INET ||
                !(p->ifa_flags&IFF_UP) || strncmp(p->ifa_name,"en",2)) continue;
            struct sockaddr_in *addr=(struct sockaddr_in *)p->ifa_addr;
            if ((ntohl(addr->sin_addr.s_addr)>>16)==0xa9fe) continue;
            name=p->ifa_name;
            inet_ntop(AF_INET,&addr->sin_addr,link->ip,sizeof(link->ip));
            if (wireless && !strcmp(name,wireless)) break;
        }
        if (name && wireless && !strcmp(name,wireless)) {
            snprintf(link->ssid,sizeof(link->ssid),"%s",wifi.ssid.UTF8String ?: "不可用");
            if (wifi.rssiValue<0) snprintf(link->signal,sizeof(link->signal),"%ld dBm",(long)wifi.rssiValue);
        } else if (name) {
            snprintf(link->ssid,sizeof(link->ssid),"有线网络");
        }
        for (struct ifaddrs *p=all;name && p;p=p->ifa_next) {
            if (!p->ifa_addr || p->ifa_addr->sa_family!=AF_LINK || strcmp(p->ifa_name,name)) continue;
            struct sockaddr_dl *addr=(struct sockaddr_dl *)p->ifa_addr;
            if (addr->sdl_alen!=6) continue;
            const unsigned char *v=(const unsigned char *)LLADDR(addr);
            snprintf(link->mac,sizeof(link->mac),"%02X:%02X:%02X:%02X:%02X:%02X",v[0],v[1],v[2],v[3],v[4],v[5]);
        }
        freeifaddrs(all);
    }
}
