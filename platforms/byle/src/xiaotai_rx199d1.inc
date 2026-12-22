#include "../runtime/include/xiaotai_start209.h"
/* 199D1. Separate writers: WiFi RX (0-2 except 2.4), lwIP (2.4,3-5,
 * 9-12,13.1-7), RTC (6-8,13.0,14). No payload copies, logging, waits or heap allocations.
 * A pbuf address is only a transient internal identity, never serialized. */
static xbb_word rxD1[15][8] XBB_STORAGE;
static xbb_word d1_recent[4] XBB_STORAGE; /* elapsed+1: short A1, short IPv4, repeat, short peer UDP */
typedef struct {xbb_word key,at,bytes,missing;} d1_tag;
static d1_tag d1_tags[8] XBB_STORAGE;
static xbb_word d1_peer[3] XBB_STORAGE;
static unsigned d1_pending,d1_size,d1_samples;
static int d1_on(void){return xbb_load(&x4_active) && xbb_load(dq196);}
static void d1_reset(void)
{
    for(unsigned i=0;i<15;i++)for(unsigned j=0;j<8;j++)xbb_store(rxD1[i]+j,0);
    for(unsigned i=0;i<4;i++)xbb_store(d1_recent+i,0);
    for(unsigned i=0;i<3;i++)xbb_store(d1_peer+i,0);
    for(unsigned i=0;i<8;i++)xbb_store(&d1_tags[i].key,0);
    d1_pending=d1_size=d1_samples=0;
}
static unsigned d1_age(unsigned index,unsigned now)
{
    unsigned stamp=xbb_load(d1_recent+index);
    return stamp?now-(origin197+stamp-1):~0U;
}
static void d1_note(unsigned index,unsigned now)
{
    xbb_store(d1_recent+index,now-origin197+1);
}
/* Each event counted once per column group. Not a count of unique faults. */
static void d1_observe(unsigned side,unsigned now)
{
    for(unsigned i=0;i<2;i++){
        unsigned dt=d1_age(i,now);
        x7_inc(rxD1[6+side]+4*i+(dt<=50?0:dt<=200?1:dt<=500?2:3));
    }
    if(side!=1){
        unsigned dt=d1_age(3,now);
        x7_inc(rxD1[14]+2*side+(dt<=50?0:dt<=200?1:dt<=500?2:3));
    }
    if(side==2)d1_note(2,now);
}
void br28_d1_event(unsigned k)
{
    if(k==0 || k==2)x209_uart(k==0?X9_TO:X9_CRC,1);
    static const unsigned char bins[]={1,5,6,19,18,20,28,29,30,31,40,41,42,43,44};
    if(k>=sizeof(bins) || !d1_on())return;
    unsigned j=bins[k];x7_inc(rxD1[j/8]+j%8);
}
/* want = protocol length + two trailer bytes; got is cbuf_read's return.
 * A1: subtract one command byte and two trailer bytes as the driver does. */
void br28_d1_uart(unsigned partial,unsigned want,unsigned got,unsigned cmd)
{
    if(cmd==161)x209_uart(X9_RXA,1);
    if(got<want)x209_uart(X9_PART,1);
    if(!d1_on())return;
    xbb_word *u=rxD1[0],*p=rxD1[1];
    d1_pending=0;
    x7_inc(u);
    if(got<want)x7_inc(u+2);
    if(got<3 || got>want || want<3 || partial>1){x7_inc(u+7);return;}
    if(cmd!=161)return;
    x7_inc(u+3);
    if(got==want)return;
    unsigned now=XBB_CLOCK(),gap=want-got;
    d1_note(0,now);
    x7_inc(u+4);
    xbb_store(p,xbb_load(p)+want);
    xbb_store(p+1,xbb_load(p+1)+got);
    x7_inc(p+(gap<=2?2:gap<=8?3:gap<=32?4:5));
    max197(p+6,gap);
    xbb_store(p+7,now-origin197);
    /* A short return on the normal read branch may still be forwarded at
     * the requested size. Only tag when forwarded length really shrank. */
    if(partial && got>3 && got-3<=1514){d1_pending=gap;d1_size=got-3;}
    else x7_inc(rxD1[2]+7);
}
static unsigned d1_key(const void *p){return (unsigned)(uintptr_t)p;}
static d1_tag *d1_slot(unsigned k){return d1_tags+(((k>>4)^(k>>9))&7);}
void br28_d1_alloc(const void *p,unsigned bytes)
{
    if(!d1_on())return;
    xbb_word *a=rxD1[2];
    x7_inc(a);
    unsigned miss=d1_pending;d1_pending=0;
    if(!p){x7_inc(a+1);return;}
    unsigned key=d1_key(p);
    d1_tag *tag=d1_slot(key);
    /* Invalidate on reuse, but do not evict another live key on a normal RX. */
    unsigned prev=xbb_load(&tag->key);
    if(prev==key)xbb_store(&tag->key,0);
    if(!miss)return;
    if(bytes!=d1_size){x7_inc(a+7);return;}
    if(prev && prev!=key)x7_inc(a+6);
    xbb_store(&tag->key,0);
    xbb_store(&tag->at,XBB_CLOCK());
    xbb_store(&tag->bytes,bytes);
    xbb_store(&tag->missing,miss);
    xbb_store(&tag->key,key);
    x7_inc(a+5);
}
/* UDP tuples exist in RAM only. Compare with the last outbound RTC audio
 * tuple. Port word is published last. A truncated header is unknown. */
static unsigned d1_u16(const unsigned char *p){return ((unsigned)p[0]<<8)|p[1];}
static unsigned d1_addr(const unsigned char *p){return (d1_u16(p)<<16)|d1_u16(p+2);}
void br28_d1_flow(const unsigned char *local,const unsigned char *peer,unsigned lp,unsigned rp)
{
    if(!owner197() || !in197 || !lp || !rp || !local || !peer)return;
    unsigned src=d1_addr(local),dst=d1_addr(peer),ports=(rp<<16)|lp;
    if(!src || !dst)return;
    if(xbb_load(d1_peer)!=ports || xbb_load(d1_peer+1)!=dst || xbb_load(d1_peer+2)!=src){
        xbb_store(d1_peer,0);
        xbb_store(d1_peer+1,dst);
        xbb_store(d1_peer+2,src);
        xbb_store(d1_peer,ports);
    }
    x7_inc(rxD1[13]);
}
static int d1_match(const unsigned char *h,unsigned n)
{
    unsigned ihl=(h[0]&15u)*4,ports=xbb_load(d1_peer);
    if(!ports || ihl<20 || n<ihl+4 || (d1_u16(h+6)&8191))return -1;
    int match=d1_addr(h+ihl)==ports && d1_addr(h+12)==xbb_load(d1_peer+1)
              && d1_addr(h+16)==xbb_load(d1_peer+2);
    return ports==xbb_load(d1_peer)?match:-1;
}
/* actual is captured BEFORE pbuf_realloc. first is the contiguous length
 * after the optional trim. Never dereference a short or freed header. */
void br28_d1_ip(const void *p,unsigned declared,unsigned actual,unsigned first,
                const unsigned char *hdr)
{
    if(declared!=actual)x209_uart(declared>actual?X9_SHORT:X9_PAD,1);
#ifdef XIAOTAI_START209
    if(actual>=declared)x209_ip(hdr,first<actual?first:actual,1);
#endif
    if(!d1_on())return;
    xbb_word *ip=rxD1[3],*e=rxD1[4];
    x7_inc(ip);
    x7_inc(ip+(declared==actual?1:declared<actual?2:3));
    unsigned proto=hdr && first>=20 && actual>=20?hdr[9]:0;
    int match=proto==17?d1_match(hdr,first<actual?first:actual):-1;
    if(match==1)x7_inc(rxD1[13]+1);
    if(declared<=actual)return;
    unsigned now=XBB_CLOCK(),key=d1_key(p),lost=declared-actual;
    unsigned miss=0;
    d1_note(1,now);
    if(proto==17)x7_inc(e);
    if(proto==6)x7_inc(e+1);
    d1_tag *tag=d1_slot(key);
    if(key && xbb_load(&tag->key)==key && now-xbb_load(&tag->at)<=1000 &&
       xbb_load(&tag->bytes)==actual+14){
        unsigned n=xbb_load(&tag->missing);
        if(xbb_load(&tag->key)==key)miss=n;
    }
    if(miss){x7_inc(e+2);if(proto==17)x7_inc(e+3);}
    max197(e+4,lost);
    unsigned ago=d1_age(2,now);
    if(ago<=200)x7_inc(e+5);
    if(match==1){
        xbb_word *q=rxD1[13];
        x7_inc(q+2);
        if(miss){x7_inc(q+3);if(miss==lost)x7_inc(q+4);}
        if(ago<=200)x7_inc(q+7);
        d1_note(3,now);
    }else if(proto==17)x7_inc(rxD1[13]+(match<0?5:6));
    if(!d1_samples)xbb_store(e+6,now-origin197);
    xbb_store(e+7,now-origin197);
    /* Keep first two and rolling final two anomalies. */
    unsigned i=d1_samples++;
    xbb_word *s=rxD1[9+(i<2?i:2+(i&1))];
    xbb_store(s,i+1);xbb_store(s+1,now-origin197);
    xbb_store(s+2,declared);xbb_store(s+3,actual);
    xbb_store(s+4,proto);xbb_store(s+5,miss);
    xbb_store(s+6,ago);xbb_store(s+7,d1_age(0,now));
}
/* Called after the native contiguous UDP-header check. A mismatch here
 * is not itself a drop; lwIP's actual drop branches are counted separately. */
void br28_d1_udp(const unsigned char *h,unsigned bytes)
{
    if(!d1_on() || !h || bytes<8)return;
    unsigned n=((unsigned)h[4]<<8)|h[5];
    if(n!=bytes)x7_inc(rxD1[5]+(n<8?7:n>bytes?5:6));
}
int br28_formatD1(char *s,unsigned cap,unsigned now,unsigned seq,unsigned part)
{
    if(seq!=xbb_load(dq196) || part>=15)return 0;
    xbb_word *p=rxD1[part];
    return snprintf(s,cap,"[X199R] %u %u %u %u:%u:%u:%u:%u:%u:%u:%u\n",
        now,seq,part,xbb_load(p),xbb_load(p+1),xbb_load(p+2),xbb_load(p+3),
        xbb_load(p+4),xbb_load(p+5),xbb_load(p+6),xbb_load(p+7));
}
