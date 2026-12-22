#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#define BK_OK 0
#define BK_FAIL -1
#define TAG "test"
#define AF_INET 2
#define SOCK_DGRAM 2
#define NTP_UNIX_EPOCH_DELTA 2208988800UL
#define BK_LOGI(tag, ...) printf(__VA_ARGS__)
#define BK_LOGE(tag, ...) printf(__VA_ARGS__)
struct addrinfo {int ai_family, ai_socktype, ai_protocol; void *ai_addr; unsigned ai_addrlen;};
static struct addrinfo addr={AF_INET,SOCK_DGRAM,0,NULL,16};
static bool s_clock_synchronized;
static int scenario, calls, allocated, freed, opened, closed;
static uint32_t tick;
static time_t wall;
static uint32_t __attribute__((unused)) rtos_get_time(void) {errno=999; return tick++;}
static time_t xiaotai_time_now(void) {return wall;}
static int xiaotai_time_set_unix(time_t t) {
    if(scenario==8)return -8;
    wall=scenario==9?t+3:t; return 0;
}
static int getaddrinfo(const char *host,const char *port,const struct addrinfo *h,struct addrinfo **out) {
    (void)host;(void)port;(void)h;calls++;tick+=140000;
    if(scenario==1 || (scenario==10 && calls==1)){*out=NULL;return -7;}
    if(scenario==11){*out=NULL;return 0;}
    *out=&addr;allocated++;return 0;
}
static void freeaddrinfo(struct addrinfo *a) {(void)a;freed++;errno=888;}
static int socket(int a,int b,int c) {
    (void)a;(void)b;(void)c;
    if(scenario==2){errno=12;return -1;}opened++;return 5;
}
static int xiaotai_net_set_recv_timeout(int fd,unsigned t) {
    (void)fd;(void)t;if(scenario==3){errno=22;return -3;}return 0;
}
static int sendto(int fd,const void *p,size_t n,int flags,void *a,unsigned len) {
    (void)fd;(void)p;(void)flags;(void)a;(void)len;
    if(scenario==4){errno=105;return -1;}return (int)n;
}
static int recv(int fd,void *p,size_t n,int flags) {
    (void)fd;(void)flags;
    if(scenario==5){errno=110;return -1;}
    if(scenario==12)return 12;
    uint32_t ntp=scenario==6?1U:(uint32_t)NTP_UNIX_EPOCH_DELTA+(scenario==7?100U:1800000000U);
    unsigned char *b=p;b[40]=ntp>>24;b[41]=ntp>>16;b[42]=ntp>>8;b[43]=ntp;
    return (int)n;
}
static int close(int fd){(void)fd;closed++;errno=777;return 0;}
#include "xiaotai_clock_sync.inc"
int main(int argc,char **argv) {
    scenario=argc>1?atoi(argv[1]):0;
    if(scenario==13)s_clock_synchronized=true;
    int rc=synchronize_clock();
    if(allocated!=freed || opened!=closed)return 90;
    printf("RESULT rc=%d calls=%d alloc=%d free=%d open=%d close=%d ready=%d\n",
           rc,calls,allocated,freed,opened,closed,s_clock_synchronized);
    return 0;
}
