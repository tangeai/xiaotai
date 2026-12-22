/* Single UART TX consumer. Look only at bytes reported committed by the
 * SDK before cbuf_read. A writer can append but cannot reuse these bytes. */
static unsigned header206(const unsigned char *data,unsigned size,unsigned at,
                          unsigned queued,unsigned *len,unsigned *crc)
{
    if(!data || at>=size || queued<7 || queued>size)return 0;
#define OCTET206(i) data[(at+(i))%size]
    if(OCTET206(0)!=0xaa || OCTET206(1)!=0x55)return 0;
    unsigned n=(OCTET206(2)<<8)|OCTET206(3);
    if(!n || n>4096 || n+6>queued)return 0;
    *len=n+6;
    *crc=(OCTET206(n+4)<<8)|OCTET206(n+5);
    return OCTET206(4);
#undef OCTET206
}
static int delay206(unsigned elapsed,unsigned waited,unsigned queued,unsigned age)
{
    return elapsed<5 && !waited && queued<=1024 && age<15;
}
static unsigned bin206(unsigned dt)
{
    return dt<2?0:dt<5?1:dt<10?2:dt<15?3:4;
}

#ifdef XIAOTAI_PACE206
#include "generic/circular_buf.h"
/* 0: fresh by gap, 1: first NACK by gap. Columns 5..7 count previous
 * fresh, repair, copy when <5ms. Other A1 is the balance. 2: TX decisions.
 * The UART worker alone advances the byte cursor and previous A1 stamp. */
static xbb_word stats206[4][8] XBB_STORAGE;
static struct {
    unsigned session,remaining,waited,seen,last,prior,wait_at,action;
} wire206;
static void reset206(void)
{
    for(unsigned i=0;i<4;i++)for(unsigned j=0;j<8;j++)xbb_store(stats206[i]+j,0);
}
int br28_paced206(void)
{
    return owner197();
}
#ifdef XIAOTAI_K_PACE
/* The UART task is the only reader. Limit inspecting the ring to one
 * committed A1, even on wrap. Never touch DMA buffers or move the cursor. */
#include "xiaotai_wx_i_frame.h"
extern unsigned xk_uart_match(const xi_wire *,unsigned,unsigned,unsigned,unsigned,unsigned);
static unsigned xk_head(const unsigned char *bytes,unsigned size,unsigned off,
                         unsigned len,unsigned crc,unsigned queued,unsigned seq){
    if(len<7U+20U+8U+222U || len>384U || len>queued || queued>size)return 0;
    xi_wire v;xi_start(&v,len-7U);
    unsigned at=off+4U;if(at>=size)at-=size;
    unsigned sum=0;
    for(unsigned i=4;i<len-2U;i++){
        unsigned char ch=bytes[at];
        if(++at==size)at=0;
        sum=crc203(sum,ch);
        if(i>4 && !v.result)xi_feed(&v,ch);
        if(v.result && v.result!=XI_HEADER)return 0;
    }
    if(sum!=crc)return 0;
    return xk_uart_match(&v,seq,len,crc,queued,wire206.last);
}
#endif
/* Zero asks the SDK to repost its TX semaphore and recheck SRDY. The
 * consumer has not read a single byte, armed DMA or acquired a lock yet. */
__attribute__((noinline)) unsigned br28_uart206(cbuffer_t *cb,unsigned n,unsigned queued)
{
    unsigned seq=xbb_load(dq196);
    if(!seq || !xbb_load(&x4_active) || !n || n>125 || n>queued)return n;
    if(seq!=wire206.session){
        memset(&wire206,0,sizeof(wire206));
        wire206.session=seq;
        wire206.prior=3;
    }
    xbb_word *p=stats206[2];
    if(!wire206.remaining){
        wire206.action=0;
        unsigned len=0,crc=0;
        unsigned offset=(unsigned)((uintptr_t)cb->read_ptr-(uintptr_t)cb->begin);
        unsigned cmd=header206(cb->begin,cb->total_len,offset,queued,&len,&crc);
        if(!cmd){x7_inc(p+6);wire206.waited=0;return n;}
#ifdef XIAOTAI_K_PACE
        /* Row 2, columns 2/3 are unused by the K release path.
         * Count complete A1 heads once, before media/CRC filtering. */
        if(cmd==0xa1 && !wire206.waited && xbb_load(&ew_running)==seq)
            xbb_store(p+2,xbb_load(p+2)+1U);
#endif
        if(cmd==0xa1 && wire206.seen){
            unsigned now=XBB_CLOCK();
            if(wire206.waited){
                wire206.action=1;
                unsigned slept=now-wire206.wait_at;
                xbb_store(p+4,xbb_load(p+4)+slept);
                max197(p+5,slept);
            }else if(now-wire206.last<5){
#ifdef XIAOTAI_K_PACE
                unsigned kind=0;
                if(xbb_load(&ew_running)==seq){
                    xbb_store(p+3,xbb_load(p+3)+1U);
                    kind=xk_head(cb->begin,cb->total_len,offset,len,crc,queued,seq);
                }
                if(kind && seq==xbb_load(dq196) && xbb_load(&x4_active)){
                    xbb_store(p+kind-1,xbb_load(p+kind-1)+1U);
                    wire206.waited=1;wire206.wait_at=XBB_CLOCK();
                    os_time_dly(1);
                    return 0;
                }
#else
                /* Correlate only a live media datagram, exactly as at DMA
                 * completion. Control, ACK and unrelated IP never sleep. */
                for(unsigned i=0;i<16;i++){
                    stamp203_t *s=stamp203+i;
                    unsigned t=xbb_load(&s->token);
                    if(!t || (t&65535U)!=crc || (xbb_load(&s->done)>>16)==(t>>16))continue;
                    unsigned age=now-xbb_load(&s->at);
                    if(t!=xbb_load(&s->token) || age>80)continue;
                    if(!delay206(now-wire206.last,wire206.waited,queued,age)){
                        wire206.action=queued>1024?3:2;
                        x7_inc(p+3);break;
                    }
                    x7_inc(p+((t>>16)&3));
                    wire206.waited=1;
                    wire206.wait_at=now;
                    os_time_dly(1);
                    return 0;
                }
#endif
            }
        }
        wire206.waited=0;
        wire206.remaining=len;
    }
    if(n>wire206.remaining){n=wire206.remaining;x7_inc(p+7);}
    return n;
}
/* Row 3 is fresh completions then their first requests in the same
 * four groups: default, deferred, age bypass, backlog bypass. */
static void group206(unsigned row,unsigned gap,unsigned prev,unsigned action)
{
    x7_inc(stats206[3]+4*row+action);
    if(gap>=5)return;
    x7_inc(stats206[row]+gap);
    if(gap<2 && prev<3)x7_inc(stats206[row]+5+prev);
}
int br28_format206(char *s,unsigned cap,unsigned now,unsigned seq,unsigned part)
{
    if(seq!=xbb_load(dq196) || part>=4)return 0;
    xbb_word *p=stats206[part];
    return snprintf(s,cap,"[X206] %u %u %u %u:%u:%u:%u:%u:%u:%u:%u\n",
        now,seq,part,xbb_load(p),xbb_load(p+1),xbb_load(p+2),xbb_load(p+3),
        xbb_load(p+4),xbb_load(p+5),xbb_load(p+6),xbb_load(p+7));
}
#endif
