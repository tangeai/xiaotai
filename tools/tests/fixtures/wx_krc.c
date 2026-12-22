#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <limits.h>
#include <modules/g711.h>
static unsigned clk;
static unsigned jiffies_msec(void){return clk;}
struct pbuf {unsigned char bytes[600];unsigned n;};
static unsigned short pbuf_copy_partial(const struct pbuf *p,void *d,unsigned short n,unsigned short off){
 if(n+off>p->n)return 0;
 memcpy(d,p->bytes+off,n);return n;
}
#define XIAOTAI_K_PACE 1
#define XIAOTAI_PACE206 1
typedef unsigned xbb_word;
#define XBB_STORAGE
#define XBB_CLOCK() clk
#define xbb_load(p) (*(p))
#define xbb_store(p,n) (*(p)=(n))
#define x7_inc(p) ((void)(p))
static unsigned dq196[1],x4_active=1,sleeps;
static void max197(unsigned *p,unsigned v){if(v>*p)*p=v;}
static int owner197(void){return 0;}
#include "xiaotai_wire203.inc"
#include "xiaotai_k_pace.inc"
#include "xiaotai_wx_h_wire.inc"
static void os_time_dly(unsigned ticks){assert(!hx_lock && ticks==1);++sleeps;}
#include "xiaotai_uart206.inc"
static void x195d_init(void){}
static unsigned rc_mode,x7_owner,x7_phase,generation,mode=7,epoch=11;
static unsigned x195q_mode(void){return mode;}
static unsigned x195_seq(void){return epoch;}
static unsigned x196_paced(void){return epoch!=0;}
static int x195_is_wechat(void){return mode==7;}
static void reset197(void){reset206();}
static char lines[3][144];
static unsigned printed;
static void xiaotai_quiet_summary_text(const char *text){
 assert(hx_lock!=1 && printed<3 && strlen(text)<sizeof lines[0]);
 strcpy(lines[printed++],text);
}
#include "transport.inc"
static unsigned char buf[271];
static unsigned char *b=buf+47;
static void be(unsigned char *p,unsigned x){p[0]=x>>24;p[1]=x>>16;p[2]=x>>8;p[3]=x;}
static void cmd(unsigned id,unsigned tx,unsigned retry){
 memset(buf,0,sizeof buf);buf[0]=0xaa;buf[1]=0x55;buf[2]=1;buf[3]=9;buf[4]=161;
 buf[17]=8;buf[19]=0x45;buf[22]=250;buf[28]=17;buf[44]=230;
 b[45]=8;be(b+50,0x20000);be(b+58,160);
 memcpy(b,"TG\002\001\001\0\003",7);be(b+7,tx);be(b+11,id);be(b+15,id*20);b[26]=1;
 b[29]=retry;b[30]=!!retry;be(b+38,tx+3);
 unsigned crc=0;for(int i=4;i<269;i++)crc=crc203(crc,buf[i]);
 buf[269]=crc>>8;buf[270]=crc;
}
static int dma(void){
 wire203_t w={0};int r=0;
 for(unsigned i=0;i<sizeof(buf);i++)r=xh_wire_byte(&w,buf[i],clk);
 return r;
}
static struct pbuf pkt;
static void ip(unsigned id,unsigned attempt){
    pkt.n=230;
    be(b+54,id*20);
    for(unsigned i=0;i<160;i++)b[62+i]=(unsigned char)(id+i);
    if(!attempt)xk_submit(id*20,b+62);
    memcpy(pkt.bytes,buf+39,230);
    xk_ip(&pkt,230);
    unsigned crc=0;
    for(int i=4;i<269;i++)crc=crc203(crc,buf[i]);
    buf[269]=crc>>8;buf[270]=crc;
}
enum { BUF=1536, AT=1509, LEN=sizeof buf };
static unsigned char ring[BUF];
static cbuffer_t cb={ring,ring+AT,BUF};
static void publish(void){
 for(unsigned i=0;i<LEN;++i)ring[(AT+i)%BUF]=buf[i];
}
static void setup(unsigned seq,unsigned id,unsigned tx,unsigned attempt,int written){
 dq196[0]=seq;
 cmd(id,tx,attempt);ip(id,attempt);
 if(written>=0)xk_queue(buf,LEN,written);
 publish();
 memset(&wire206,0,sizeof wire206);wire206.session=seq;
 wire206.seen=1;wire206.last=clk-2;
}
static unsigned head(unsigned bytes){return br28_uart206(&cb,125,bytes);}
static void once(unsigned kind){
 unsigned n=sleeps,count=stats206[2][kind];
 assert(head(LEN)==0);
 assert(!wire206.remaining && sleeps==n+1 && stats206[2][kind]==count+1);
 ++clk;assert(head(LEN)==125 && sleeps==n+1 && wire206.remaining==LEN);
 wire206.remaining-=125;assert(head(LEN-125)==125);
 wire206.remaining-=125;assert(br28_uart206(&cb,21,21)==21 && sleeps==n+1);
 wire206.remaining-=21;
 for(unsigned i=0;i<LEN;++i)assert(ring[(AT+i)%BUF]==buf[i]);
 assert(dma()==161);
}
int main(void){

 /* Boot with nonzero spinlock SRAM, before any worker is running. */
 hx_lock=0xa5a5a5a5U;hx_seq=99;ew_running=99;dq196[0]=99;
 byle_transport_init();
 assert(!hx_lock && !hx_seq && !ew_running && !x4_active && !*dq196);
 assert(xk_dirty==1 && xk_gate==XK_BYPASS);
 x4_active=1;
 clk=300;xk_begin(5,1);
 setup(5,40,1,0,LEN);once(0);
 setup(5,40,2,1,LEN);once(1);
 setup(5,41,3,0,LEN);wire206.last=clk-5;assert(head(LEN)==125);
 setup(5,42,4,0,LEN);clk+=15;wire206.last=clk-1;assert(head(LEN)==125);
 setup(5,43,5,0,LEN);assert(head(LEN-1)==125);
 setup(5,44,6,0,LEN);assert(head(LEN+9)==125);
 setup(5,45,7,0,LEN);assert(head(1025)==125);
 setup(5,46,8,0,LEN);ring[(AT+4)%BUF]=0x21;assert(head(LEN)==125);
 setup(5,47,9,0,LEN);ring[(AT+112)%BUF]^=1;assert(head(LEN)==125);
 setup(5,48,10,0,LEN);hx_lock=1;assert(head(LEN)==125);hx_lock=0;
 setup(5,49,11,0,0);assert(head(LEN)==125);
 setup(5,50,12,0,LEN-1);assert(head(LEN)==125);
 setup(5,51,13,0,-1);assert(head(LEN)==125);
 setup(5,52,14,0,LEN);cmd(52,98,0);publish();assert(head(LEN)==125);
 setup(5,53,15,0,LEN);assert(dma()==161);assert(head(LEN)==125);
 setup(5,54,16,0,LEN);wire206.remaining=12;assert(head(LEN)==12);
 setup(6,55,17,0,LEN);assert(head(LEN)==125);
 setup(5,56,18,0,LEN);xk_end();assert(head(LEN)==125 && sleeps==2);
 xk_begin(7,1);
 setup(7,57,19,0,LEN);x4_active=0;assert(head(LEN)==125);x4_active=1;
 setup(7,58,20,0,LEN);wire206.seen=0;assert(head(LEN)==125);
 clk=UINT_MAX-3;setup(7,59,21,0,LEN);clk+=5;wire206.last=clk-4;once(0);
 xk_end();assert(sleeps==3);
 xk_begin(8,0);setup(8,70,24,0,LEN);assert(head(LEN)==125 && sleeps==3);
 xk_begin(9,1);
 setup(9,71,25,1,LEN);assert(head(LEN)==125);
 setup(9,72,26,0,-1);pkt.bytes[100]^=1;
 clk+=16; xk_ip(&pkt,230);xk_queue(buf,LEN,LEN);wire206.last=clk-2;assert(head(LEN)==125);
 setup(9,73,27,0,-1);pkt.n=211;clk+=16;xk_ip(&pkt,230);
 xk_queue(buf,LEN,LEN);wire206.last=clk-2;assert(head(LEN)==125);
 setup(9,74,28,0,LEN);xk_end();xk_begin(10,1);dq196[0]=10;wire206.session=10;assert(head(LEN)==125);
 assert(sleeps==3);xk_end();
 /* Exercise release lifecycle functions and absence of session output. */
 x4_active=0;
 byle_transport_begin();
 assert(ew_running==epoch && hx_seq==epoch && !hx_lock && xk_gate==XK_ON);
 setup(epoch,10,1,0,LEN);once(0);
 setup(epoch,10,2,1,LEN);once(1);
 setup(epoch,11,3,0,LEN);wire206.last=clk-5;assert(head(LEN)==125);
 setup(epoch,12,4,0,LEN);assert(head(LEN+2)==125);
 setup(epoch,13,5,0,LEN);assert(head(1025)==125);
 setup(epoch,14,6,0,LEN);clk+=15;wire206.last=clk-2;assert(head(LEN)==125);
 setup(epoch,15,7,0,0);assert(head(LEN)==125);
 setup(epoch,16,8,0,LEN);ring[(AT+112)%BUF]^=1;assert(head(LEN)==125);
 assert(!printed && sleeps==5);
 byle_transport_end();
 assert(!ew_running && !hx_lock && !x4_active && printed==0);
 printed=0;epoch=12;mode=3;byle_transport_begin();
 setup(epoch,17,9,0,LEN);assert(head(LEN)==125 && !ew_running && !stats206[2][2]);
 byle_transport_end();
 assert(printed==0);
 printed=0;epoch=0;mode=7;byle_transport_begin();
 assert(!ew_running && xk_gate==XK_NO_SEQ);
 byle_transport_end();
 assert(printed==0);
 printed=0;epoch=13;hx_lock=1;byle_transport_begin();
 assert(!ew_running && hx_lock==1 && xk_gate==XK_BUSY);
 hx_lock=0;byle_transport_end();
 assert(printed==0);
 printed=0;epoch=14;byle_transport_begin();assert(ew_running==epoch);
 setup(epoch,20,10,0,LEN);xk_end();hx_lock=1;
 xk_counts snapshot;
 xk_snapshot(epoch,&snapshot);assert(!snapshot.ok && !snapshot.sub && hx_lock==1);
 hx_lock=0;xk_snapshot(epoch+1,&snapshot);assert(!snapshot.ok && !snapshot.q);
 xk_snapshot(epoch,&snapshot);assert(snapshot.ok && snapshot.sub==1);
 byle_transport_end();assert(printed==0 && !hx_lock && sleeps==5);
 byle_transport_init();assert(!xk_dirty && !ew_running && !hx_seq && !hx_lock);
 puts("PASS RC3 dirty boot, clean boot, lifecycle, admission, quiet teardown, lock ownership");
 puts("PASS RC K real IP, audio fingerprint, retries, A1 guards, queue, bypass, CRC, wraps, contention, session, AI");
 return 0;
}
