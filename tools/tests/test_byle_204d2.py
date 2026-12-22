"""Replay ACE86S module recovery and time-limited DNS without a live network."""
import sys
import unittest
from test_s3_product_regressions import ROOT, function, run_c


BOARD = ROOT / "platforms/byle"
INC = [BOARD / "runtime/include", BOARD / "net"]


class Bringup204D2(unittest.TestCase):
    def test_module_owns_join(self):
        run_c(r"""
#include <assert.h>
#include "xiaotai_net204d2.h"
int main(void) {
    assert(join204(0,0,0,1,0,0,0)==JOIN_WAIT);
    assert(join204(6457,1,1,1,0,0,0)==JOIN_READY);
    assert(join204(6500,1,1,0,0,0,0)==JOIN_READY);
    assert(join204(11000,1,0,1,0,0,0)==JOIN_WAIT);
    assert(join204(9000,0,1,1,0,0,0)==JOIN_WAIT);
    assert(join204(10000,0,0,1,0,0,0)==JOIN_SAVED);
    assert(join204(10100,0,0,1,1,10000,0)==JOIN_WAIT);
    assert(join204(12000,0,0,0,0,0,0)==JOIN_SETUP);
    assert(join204(0,1,1,1,0,0,1)==JOIN_SETUP);
    assert(join204(50000,0,0,1,2,20000,0)==JOIN_SETUP);
    assert(join204(50000,1,1,1,2,20000,0)==JOIN_READY);
    assert(join204(20000,1,0,1,1,10000,0)!=JOIN_SAVED);
}
""", include_dirs=INC)

    def test_recovery_after_long_outage(self):
        source = (BOARD / 'runtime/src/xiaotai_network.c').read_text()
        run_c(r"""
#include <assert.h>
#include <setjmp.h>
#include <stdatomic.h>
#include <stdbool.h>
#include "xiaotai_net204d2.h"
static atomic_bool s_provisioning, s_ready;
typedef struct {char ssid[4],password[4];} xiaotai_wifi_credentials_t;
static unsigned now, connected, joins, provisions, lost;
static jmp_buf finish;
#define X202(e,g,v) ((void)0)
#define NET204_STA(e,g) ((void)0)
#define WIFI_STA_CONNECT_SUCC 1
#define wifi_get_sta_connect_state() (now < 1000 || now >= 75000)
#define xiaotai_net_ip_current() (now < 1000 || now >= 75500)
#define rtos_get_time() now
static void xiaotai_net_lost(void){lost++;}
static void mark_ready_once(void){s_ready=true;connected++;}
static void provisioning_loop(void){provisions++;}
static void xiaotai_net_join_wifi(const char *a, const char *b){
    assert(!wifi_get_sta_connect_state() && now>=11000); joins++;
}
static void os_time_dly(unsigned ticks){
    now+=10*ticks;
    if (now>=78000)longjmp(finish,1);
}
""" + function(source,"follow_module") + """
int main(void){
    xiaotai_wifi_credentials_t c={0};
    if(!setjmp(finish))follow_module(&c,true);
    assert(connected==2 && lost==1 && joins && !provisions && s_ready);
    s_provisioning=true;
    follow_module(&c,true);assert(provisions==1);
}
""",include_dirs=INC)

    def test_services_offline_and_resume(self):
        run_c(r"""
#include <assert.h>
#define XIAOTAI_204D2 1
#include "xiaotai_net_prompt.h"
int main(void) {
    net204_state s={0};
    assert(!net204_step(&s,100,0,1,0,0));
    assert(!net204_step(&s,15099,0,1,0,0));
    assert(net204_step(&s,15100,0,1,0,0)==NET204_BUSY);
    net204_sent(&s,15100);
    assert(!net204_step(&s,35100,0,1,0,0));
    assert(!net204_step(&s,36000,0,1,1,0));
    assert(!net204_step(&s,37000,0,1,0,0));
    assert(net204_step(&s,52000,0,1,0,0)==NET204_BUSY);
    assert(!net204_step(&s,52100,0,1,1,0));
    assert(!net204_step(&s,55000,0,0,0,0));
    assert(net204_step(&s,58000,0,0,0,0)==NET204_DOWN);
    assert(!net204_step(&s,60000,0,1,1,0));
    assert(!net204_step(&s,77000,0,1,1,0));
}
""",include_dirs=INC)

    def test_real_resolver_timeout_late_callback_and_generation(self):
        run_c(r"""
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <string.h>
#define DNS_MAX_SERVERS 5
#define ERR_INPROGRESS -5
#define AF_INET 2
#define lwip_htons(x) ((x)<<8)
typedef int err_t;
typedef struct { uint32_t addr; } ip_addr_t;
struct sockaddr_in {unsigned sin_len, sin_family, sin_port;struct {unsigned s_addr;} sin_addr;};
static unsigned gen=1, ms=0, lock, mode, dns_calls, logs, answered;
static ip_addr_t servers[5], gw={10}, answer={111}, wrong={222};
static void *last_arg, *stale;
static void (*notify)(const char *,const ip_addr_t *,void *);
static unsigned xiaotai_net_dhcp_generation(void){return gen;}
static bool xiaotai_net_link_ready(void){return true;}
static unsigned rtos_get_time(void){return ms;}
#define netif_default gen
#define netif_ip4_gw(n) (&gw)
#define LOCK_TCPIP_CORE() assert(++lock==1)
#define UNLOCK_TCPIP_CORE() assert(--lock==0)
#define X202(e,g,v) do {assert(!lock);(void)(g);(void)(v);logs++;} while(0)
#define IP_ADDR4(p,a,b,c,d) ((p)->addr=(unsigned)(a)|((b)<<8)|((c)<<16)|((unsigned)(d)<<24))
static const ip_addr_t *dns_getserver(unsigned n){assert(lock);return &servers[n];}
static void dns_setserver(unsigned n,const ip_addr_t *v){assert(lock);servers[n]=*v;}
static int ip4addr_aton(const char *s,ip_addr_t *ip){
    if(strcmp(s,"1.1.1.1"))return 0;
    ip->addr=0x01010101;return 1;
}
static int dns_gethostbyname(const char *host,ip_addr_t *ip,
              void (*cb)(const char *,const ip_addr_t *,void *),void *arg){
    assert(lock);dns_calls++;notify=cb;last_arg=arg;
    if(mode==2){*ip=answer;return 0;}
    return ERR_INPROGRESS;
}
static void os_time_dly(int ticks);
#include "xiaotai_dns204.inc"
static void os_time_dly(int ticks){
    assert(!lock);ms+=ticks*10;
    if(mode==3){xiaotai_net_lost();return;}
    if(mode==1 || mode==4){
        LOCK_TCPIP_CORE();
        if(stale){notify("old",&wrong,stale);stale=NULL;}
        assert(!waiters[0].done);
        notify("now",mode==1 ? &answer : NULL,last_arg);
        UNLOCK_TCPIP_CORE();
    }
}
static int resolve(const char *name) {
    struct sockaddr_in r={0};
    int rc=xiaotai_net_resolve(name,123,&r,1,2400);
    assert(!lock);
    if(!rc){
        assert(r.sin_family==AF_INET && r.sin_len==sizeof(r) && r.sin_port==(123<<8));
        answered=r.sin_addr.s_addr;
    }
    return rc;
}
int main(void){
    IP_ADDR4(&servers[0],121,86,65,35);
    xiaotai_net_setup_dns();
    assert(xiaotai_net_ip_current() && servers[0].addr==10);
    assert(resolve("1.1.1.1")==0 && !dns_calls);
    ms=UINT32_MAX-999U;
    assert(resolve("old")==-100 && ms==1400 && servers[0].addr!=10);
    stale=last_arg;mode=1;
    assert(resolve("now")==0 && answered==111 && dns_calls==2);
    mode=2;assert(resolve("cache")==0 && ms==1410);
    mode=4;assert(resolve("negative")==-101);
    mode=3;assert(resolve("loss")==-102 && !xiaotai_net_ip_current());
    gen++;gw.addr=20;servers[0].addr=30;
    xiaotai_net_setup_dns();
    assert(servers[0].addr==30 && servers[1].addr==20);
    for(unsigned i=0;i<5;i++)assert(servers[i].addr!=10);
    assert(xiaotai_net_ip_current() && logs);
    gen++;assert(!xiaotai_net_ip_current());
}
""",include_dirs=INC)

    def test_ntp_cleanup_and_fallback(self):
        src=(ROOT/'tools/tests/fixtures/byle_clock_stages.c').read_text()
        fixture=src.split('#include "xiaotai_clock_sync.inc"')[0]
        fixture=fixture.replace("int flags,void *a,unsigned len","int flags,const void *a,unsigned len")
        run_c(fixture+r"""
#include <assert.h>
#define XIAOTAI_204D2 1
#define XIAOTAI_TX_DIAG 0
#define X202(e,g,v) ((void)(v))
struct sockaddr_in { unsigned dummy; };
static int xiaotai_net_set_send_timeout(int fd,unsigned t){return scenario==14;}
static int xiaotai_net_resolve(const char *host,unsigned port,struct sockaddr_in *r,
                                unsigned stage,unsigned budget){
    assert(port==123 && budget==2400 && stage==(unsigned)++calls);
    return scenario==1 || (scenario==10 && stage==1) ? -100 : 0;
}
#include "xiaotai_clock_sync.inc"
int main(void){
    for(scenario=0;scenario<=14;scenario++) {
        if(scenario==11)continue;
        s_clock_synchronized=scenario==13;
        calls=opened=closed=0;
        int rc=synchronize_clock();
        assert(opened==closed && allocated==0 && freed==0);
        assert((rc==0)==(scenario==0||scenario==10||scenario==13));
        assert(calls==(scenario==13 ? 0 : scenario==0 ? 1 : 2));
    }
}
""",include_dirs=[BOARD / 'runtime/src'])


if __name__ == "__main__":
    unittest.main()
