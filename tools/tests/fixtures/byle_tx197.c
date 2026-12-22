/* Deterministic task and socket stand-ins, real select loop and TX hooks. */
#include <assert.h>
#include <stdio.h>
#include <sys/select.h>
#include <stdint.h>
#ifdef XIAOTAI_WX202
#define XIAOTAI_DIAG_PROFILE 202
static unsigned edge;
unsigned phone202_edge(unsigned now){return edge && now-edge<48?edge:0;}
#else
#define XIAOTAI_DIAG_PROFILE 201
#endif
#define XIAOTAI_WX201 1
static int near201;
int phone201_active(unsigned at){(void)at;return near201;}
#define XIAOTAI_WX200 1
static int recent200;
int phone200_recent(unsigned at){(void)at;return recent200;}
#define XIAOTAI_WX199 1
#define XIAOTAI_199D1 1
#define XIAOTAI_WX198 1
#define XIAOTAI_BR28_AUDIO_198 1
unsigned x196_round(void){return 4;}
#define XIAOTAI_WX196 1
#define XIAOTAI_BR28_AUDIO_197 1
#define __BYLE__ 1
#define XBB_STORAGE
#define XBB_CLOCK() tick
#define X7_SELF() self
#define SA_GetTickCount() tick
#define SA_Sleep(ms) do {tick+=10; ++sleeps;}while(0)
typedef unsigned xbb_word, OS_SEM;
static unsigned tick,self=1,x7_owner=1,x7_phase=5,x4_active=1,dq196[1]={1};
static unsigned sleeps,signal_in_wait,readable;
static void x7_audio(unsigned id){assert(id==1);x7_owner=self;}
static unsigned xbb_load(unsigned *w){return *w;}
static void xbb_store(unsigned *w,unsigned n){*w=n;}
static void x7_inc(unsigned *w){++*w;}
void br28_wx197_ready(void);
static int os_sem_post(OS_SEM *p){++*p;return 0;}
static int os_sem_pend(OS_SEM *p,unsigned n)
{
    assert(n==1);
    if(signal_in_wait){tick+=2;br28_wx197_ready();readable=signal_in_wait==2;}
    if(*p){--*p;return 0;}
    tick+=10;
    return 1;
}
#include "../../../platforms/byle/src/xiaotai_tx197.inc"
#include "jl701n_select.c"
#include "xiaotai_rtc_profile.h"
#include "rtc_wait.inc"

int jl701n_zero_select(int n,jl701n_vendor_set *r,jl701n_vendor_set *w,jl701n_vendor_set *e,struct timeval *tv)
{
    assert(n==2 && w && e && !w->bits[0] && !e->bits[0] && !tv->tv_usec && (r->bits[0]&2));
    r->bits[0]=readable?2:0;
    return readable;
}
static int poll_read_us(unsigned usec)
{
    fd_set r;
    FD_ZERO(&r);FD_SET(1,&r);
    struct timeval tv={0,usec};
    postpoll197=1;
    fd_set w,e;
    FD_ZERO(&w);FD_ZERO(&e);
    int rc=jl701n_rtc_select(2,&r,&w,&e,&tv);
    assert(rc==!!FD_ISSET(1,&r));
    return rc;
}
static int poll_read(void){return poll_read_us(1000);}
int main(void)
{
#ifdef XIAOTAI_WX202
    reset197();
    for(unsigned i=0;i<72;i++){
        tick=20*i;br28_admit198(i,tick);fresh200(i);
    }
    assert(credit200==72);
    recent200=1;edge=tick=1440;br28_admit198(72,tick);fresh200(72);
    assert(br28_back202(72,0)==2 && br28_copy200_allow(70));
    br28_copy200_done(70,0);tick+=10;
    assert(br28_back202(72,1)==1 && br28_idle201_allow(71));
    br28_copy200_done(71,0);
    assert(!br28_copy200_allow(70) && !br28_idle201_allow(71) && credit200==48);
    br28_request198(70,1,1);br28_request198(71,2,1);
    assert(extra202[4]==1 && extra202[5]==1);
    tick+=10;br28_admit198(73,tick);fresh200(73);assert(!br28_back202(73,0));
    reset197();edge=recent200=0;
    for(unsigned i=0;i<60;i++){tick=i*20;br28_admit198(i,tick);fresh200(i);}
    br28_request198(58,1,1);edge=tick=1200;recent200=1;
    br28_admit198(60,tick);fresh200(60);
    assert(!br28_back202(60,0) && !br28_copy200_allow(58));
    assert(br28_back202(60,1)==1);
    tick+=75;assert(!br28_idle201_allow(59));
    reset197();assert(!br28_back202(60,1));
    return 0;
#endif
    reset197();
    for(unsigned j=0;j<63;j++){
        tick=20*j;recent200=(j>=55);
        br28_admit198(j,tick);fresh200(j);
    }
    tick+=20;
    assert(!br28_copy200_allow(1) && br28_copy200_allow(62));
    br28_copy200_done(62,0);
    assert(!br28_copy200_allow(62) && credit200==50);
    br28_request198(62,1,1);
    assert(tx200[1][4]==1);
    br28_dma200(1,0,1,125);br28_dma200(0,1,0,48);br28_ready200(1);
    assert(tx200[2][1]==173 && tx200[2][2]==1 && tx200[2][3]==1 && tx200[2][5]==1 && tx200[2][7]==1);
    recent200=tick=0;reset197();assert(!tx200[2][0] && !credit200);
    near201=1;
    for(unsigned i=0;i<60;i++){tick=20*i;br28_admit198(i,tick);fresh200(i);}
    tick+=10;assert(!br28_idle201_allow(59));
    br28_request198(54,2,1);
    assert(br28_idle201_allow(59) && credit200==50);
    br28_udp197(0);br28_copy200_done(59,0);
    assert(tx201[1][4]==1 && tx201[0][5]==1 && !br28_copy200_allow(59));
    br28_request198(59,1,1);assert(tx201[0][6]==1);
    tick=1200;br28_admit198(60,tick);fresh200(60);tick+=10;
    assert(!br28_idle201_allow(60));
    tick=1220;recent200=1;br28_admit198(61,tick);fresh200(61);tick+=10;
    assert(br28_idle201_allow(61));br28_copy200_done(61,-4096);
    tick+=10;assert(!br28_copy200_allow(61));
    br28_dma200(1,0,0,120);tick+=6;br28_ready200(0);
    assert(tx201[2][5]==1 && tx201[2][2]==6);
    br28_power201(0,40);br28_power201(0,41);br28_power201(1,34);
    assert(power201[1]==1 && power201[2]==1 && power201[3]==1);
    tick=recent200=near201=0;reset197();
    unsigned char ip[100]={0},udp[8]={0};ip[0]=0x45;ip[9]=17;
    ip[12]=1;ip[16]=2;ip[21]=33;ip[23]=44;
    in197=1;br28_d1_flow(ip+16,ip+12,44,33);in197=0;
    unsigned id=3;
    tick=100;
    br28_d1_uart(1,117,97,161);
    br28_d1_event(0);
    br28_d1_alloc(&id,94);
    tick=104;
    br28_d1_ip(&id,100,80,80,ip);
    br28_d1_event(6);br28_d1_event(8);
    br28_request198(1,2,0);
    tick=155;br28_request198(1,1,1);
    tick=310;d1_observe(0,tick);
    assert(rxD1[0][4]==1 && rxD1[3][3]==1 && rxD1[4][3]==1);
    assert(rxD1[8][0]==1 && rxD1[7][5]==1 && rxD1[6][6]==1);
    br28_d1_uart(0,117,117,161);br28_d1_alloc(&id,114);
    br28_d1_ip(&id,80,100,80,ip);
    ip[21]=34;br28_d1_ip(&id,120,100,100,ip);
    assert(rxD1[13][4]==1 && rxD1[13][6]==1 && rxD1[13][2]==1);
    br28_d1_event(6);br28_d1_event(8);
    assert(rxD1[4][2]==1 && rxD1[3][2]==1);
    udp[5]=90;br28_d1_udp(udp,80);
    assert(rxD1[5][5]==1);
    tick=700;d1_observe(2,tick);
    assert(rxD1[8][3]==1 && rxD1[8][6]==1);
    char diag[160];
    for(unsigned i=0;i<15;i++){
        int n=br28_formatD1(diag,sizeof(diag),1000,1,i);
        assert(n>0 && n<(int)sizeof(diag));fputs(diag,stdout);
    }
    dq196[0]=0;br28_d1_uart(0,117,97,161);assert(rxD1[0][4]==1);
    dq196[0]=1;tick=0;reset197();
    assert(!rxD1[0][4]);d1_observe(0,tick);assert(rxD1[6][3]==1);
    ready197=1;
    /* Reproduce the effective application override, not the 1 ms default. */
    assert(!poll_read_us(20000) && tick==10 && !sleeps);
    br28_wx197_ready();
    assert(!poll_read() && tick==10);
    seen197=posted197;signal_in_wait=2;
    assert(poll_read_us(20000) && tick==12 && !armed197);
    signal_in_wait=readable=0;
    assert(tx197[T197_WAKE][5]==1 && tx197[T197_WAKE][3]==1);
    assert(!poll_read_us(0) && tick==12 && tx198[0][2]==2);
    self=2;assert(!poll_read_us(20000) && sleeps==2);
    self=1;dq196[0]=0;assert(!poll_read() && sleeps==3);
    dq196[0]=1;ready197=0;assert(!poll_read() && sleeps==4);
    reset197();
    x7_owner=0;
    for(unsigned i=0;i<4;i++){
        tick=50+20*i;
        br28_admit198(i,tick-3);
        br28_tx197_begin(0,0,4,5,1);
        br28_packet198(i);br28_packet199(i,0,i>0,i>0,i?412:202);
        time197(8,1);time197(9,1);
        tick++;
        time197(9,0);wifi197(5,250);
        br28_udp197(0);br28_sendmsg197(250);
        time197(8,0);br28_tx197_end(0);
        br28_tx197_begin(1,1,8,7,2);
        br28_packet199(i,1,1,0,202);
        wifi197(5,250);br28_udp197(0);br28_tx197_end(0);
    }
    br28_tx197_begin(0,0,0,0,1);
    br28_sendmsg197(-1);br28_tx197_end(-4096);
    assert(tx197[T197_SEND][2]==1 && tx197[T197_PATH][7]==1);
    assert(tx197[T197_REPAIR][1]==4 && tx197[T197_COST][3]==4);
    for(unsigned i=1;i<=3;i++)assert(tx197[i][0]==4 && tx197[i][4]==3);
    br28_history197(1,5);br28_history197(0,2);br28_history197(6,38);
    assert(tx197[T197_NACK][6]==5 && tx197[T197_EVICT][2]==1);
    br28_request198(1,1,1);br28_remove198(1,1);
    br28_request198(1,2,0);br28_request198(65,1,0);
    assert(tx198[1][3]==4 && tx198[1][1]==16 && tx198[3][0]==1);
    assert(tx198[5][1]==1 && tx198[5][7]==1);
    wifi197(9,350);tick+=6;wifi197(1,125);wifi197(10,0);
    assert(tx199[0][2]==3 && tx199[0][5]==4 && tx199[1][1]==1);
    assert(tx199[3][1]==1 && tx199[3][5]==1);
    char line[160];
    br28_peer199(0,2,42,3100,0);
    br28_peer199(1,150,3,2,1);
    br28_peer199(2,147,0,80,110000);
    assert(tx199[5][4]==42 && tx199[6][3]==1 && tx199[6][4]==147);
    for(unsigned i=0;i<7;i++){
        int n=br28_format199(line,sizeof(line),123,1,i);
        assert(n>0 && n<(int)sizeof(line));fputs(line,stdout);
    }
    for(unsigned i=0;i<6;i++){
        int n=br28_format198(line,sizeof(line),123,1,i);
        assert(n>0 && n<(int)sizeof(line));
        fputs(line,stdout);
    }
    for(unsigned i=0;i<T197_ROWS;i++){
        assert(br28_format197(line,sizeof(line),123,1,i)>0);
        fputs(line,stdout);
    }
    return 0;
}
