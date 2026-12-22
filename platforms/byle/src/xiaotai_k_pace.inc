/* Production K pacing. Only the MCU's submitted WeChat A-law, IP and
 * completed cbuf records can authorize a one-tick defer. No TiRTC callbacks.
 * Try the cross-core lock once. Ambiguous or stale inputs always pass. */
#include "xiaotai_wx_i_frame.h"
struct pbuf;
extern unsigned short pbuf_copy_partial(const struct pbuf *,void *,unsigned short,unsigned short);
enum { XK_RECENT=32, HX_N=64 };
typedef struct {
    unsigned fid,pts,tx,ss,sent,queued;
    unsigned short klen,kcrc;
    unsigned char attempt,active,repair,qok,done,kheld;
} hx_frame;
typedef struct {unsigned stamp,hash,valid,used;} xk_submission;
static struct {
    hx_frame frame[HX_N];
    xk_submission recent[XK_RECENT];
    unsigned next,kq[8],ip_ok,q_ok;
} hx;
_Static_assert(sizeof(hx)<=3072,"bounded WeChat pacing state");
static unsigned hx_lock XBB_STORAGE, hx_seq XBB_STORAGE, ew_running XBB_STORAGE;
#define EW_LOAD(x) __atomic_load_n(&(x),__ATOMIC_ACQUIRE)
#define EW_STORE(x,v) __atomic_store_n(&(x),(v),__ATOMIC_RELEASE)
/* Only the lifecycle owner reads/writes these. The boot path is single-shot,
 * before registration of workers. Spinlock SRAM has no BSS zeroing contract. */
enum { XK_BYPASS=0, XK_ON=1, XK_NO_SEQ=2, XK_BUSY=3 };
static unsigned xk_dirty,xk_gate;
static void xk_init(void){
    xk_dirty=EW_LOAD(hx_lock)!=0;
    EW_STORE(ew_running,0);
    EW_STORE(hx_seq,0);
    EW_STORE(hx_lock,0);
    xk_gate=XK_BYPASS;
}
static int xh_take(unsigned channel){
    (void)channel;
    unsigned zero=0;
    return __atomic_compare_exchange_n(&hx_lock,&zero,1,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
}
static int xk_take(unsigned seq){
    if(!seq || !xh_take(0))return 0;
    if(EW_LOAD(ew_running)==seq && EW_LOAD(hx_seq)==seq)return 1;
    EW_STORE(hx_lock,0);
    return 0;
}
static void xk_begin(unsigned seq,int wechat){
    EW_STORE(ew_running,0);
    xk_gate=XK_BYPASS;
    if(!wechat)return;
    if(!seq){xk_gate=XK_NO_SEQ;return;}
    /* A live worker may still own the prior session. Never force it open. */
    if(!xh_take(0)){xk_gate=XK_BUSY;return;}
    memset(&hx,0,sizeof hx);
    xk_gate=XK_ON;
    EW_STORE(hx_seq,seq);
    EW_STORE(ew_running,seq);
    EW_STORE(hx_lock,0);
}
static void xk_end(void){EW_STORE(ew_running,0);}
/* After xk_end, snapshot under one try-lock. Never print under lock.
 * A bypassed or contended session must not report a previous call's stats. */
typedef struct {unsigned ok,sub,ip,q,cand,skip[5];} xk_counts;
static void xk_snapshot(unsigned seq,xk_counts *out){
    memset(out,0,sizeof *out);
    if(xk_gate!=XK_ON || !seq || !xh_take(0))return;
    if(!EW_LOAD(ew_running) && EW_LOAD(hx_seq)==seq){
        out->ok=1;
        out->sub=hx.next;out->ip=hx.ip_ok;out->q=hx.q_ok;
        out->cand=hx.kq[0];
        memcpy(out->skip,hx.kq+1,sizeof out->skip);
    }
    EW_STORE(hx_lock,0);
}
static unsigned ew_g(const unsigned char *p){return (xi_be(p)<<16)|xi_be(p+2);}
static int fw_valid(const unsigned char *b,unsigned n){
    return b && n>=42 && ew_g(b)==0x54470201U && b[4]==1 && !b[5] &&
           b[6]==3 && !xi_be(b+23) && xi_be(b+25)==1;
}
static hx_frame *xh_match(const unsigned char *b){
    unsigned id=ew_g(b+11);
    hx_frame *r=hx.frame+(id&(HX_N-1));
    return r->active && r->fid==id && r->tx==ew_g(b+7) && r->ss==ew_g(b+38) &&
           r->pts==ew_g(b+15) && r->attempt==b[29]?r:NULL;
}
static unsigned xk_hash(unsigned h,const unsigned char *b,unsigned n){
    while(n--)h=(h^*b++)*16777619U;
    return h;
}
void xk_submit(unsigned stamp,const unsigned char *audio){
    unsigned seq=EW_LOAD(ew_running);
    if(!seq || !audio)return;
    unsigned hash=xk_hash(2166136261U,audio,160);
    if(!xk_take(seq))return;
    hx.recent[hx.next++&(XK_RECENT-1)]=(xk_submission){stamp,hash,1,0};
    EW_STORE(hx_lock,0);
}
/* Called before ip4_output_if_src. K identified an 8-byte UDP header
 * plus 222 bytes including the 42-byte TG header and 172-byte audio tail. */
__attribute__((noinline)) void xk_ip(const struct pbuf *p,unsigned total){
    unsigned seq=EW_LOAD(ew_running);
    if(!seq || !p || total!=230)return;
    unsigned char b[42],chunk[40];
    if(pbuf_copy_partial(p,b,42,8)!=42 || !fw_valid(b,42) ||
       pbuf_copy_partial(p,chunk,12,58)!=12 || ew_g(chunk)!=0x20000U ||
       ew_g(chunk+8)!=160)return;
    unsigned stamp=ew_g(chunk+4),hash=2166136261U;
    for(unsigned at=70;at<230;at+=40){
        if(pbuf_copy_partial(p,chunk,40,at)!=40)return;
        hash=xk_hash(hash,chunk,40);
    }
    unsigned id=ew_g(b+11),pts=ew_g(b+15),tx=ew_g(b+7),ss=ew_g(b+38);
    unsigned now=XBB_CLOCK();
    if(!xk_take(seq))return;
    for(unsigned j=0;j<XK_RECENT;j++){
        xk_submission *s=hx.recent+j;
        if(!s->valid || s->stamp!=stamp || s->hash!=hash)continue;
        hx_frame *r=&hx.frame[id&(HX_N-1)];
        if(!b[29] && !s->used){
            s->used=1;
            *r=(hx_frame){.active=1,.fid=id,.pts=pts};
        }else if(s->used && b[30]==1 && r->active && r->fid==id && r->pts==pts &&
                 b[29]>r->attempt && (tx!=r->tx || ss!=r->ss)){
            r->repair=1;
        }else break;
        r->klen=r->kcrc=r->kheld=r->done=r->qok=0;
        r->tx=tx;r->ss=ss;r->attempt=b[29];r->sent=now;
        ++hx.ip_ok;
        break;
    }
    EW_STORE(hx_lock,0);
}
static int xk_valid(const xi_wire *v){
    return v && v->result==XI_HEADER && !v->bundle && v->end-v->at==222 && fw_valid(v->h,42);
}
__attribute__((noinline)) void xk_queue(const unsigned char *s,unsigned n,int rc){
    unsigned seq=EW_LOAD(ew_running);
    if(!seq || !s || n<257 || n>384 || (unsigned)rc!=n ||
       s[0]!=0xaa || s[1]!=0x55 || xi_be(s+2)+6U!=n || s[4]!=161)return;
    unsigned now=XBB_CLOCK();
    xi_wire v;xi_start(&v,n-7);
    for(unsigned i=5;i<n-2 && !v.result;i++)xi_feed(&v,s[i]);
    if(!xk_valid(&v) || !xk_take(seq))return;
    hx_frame *r=xh_match(v.h);
    if(r && !r->done && !r->qok){
        r->klen=(unsigned short)n;r->kcrc=(unsigned short)xi_be(s+n-2);
        r->qok=1;r->queued=now;
        ++hx.q_ok;
    }
    EW_STORE(hx_lock,0);
}
void xi_dma_frame(const xi_wire *v,unsigned now){
    (void)now;
    unsigned seq=EW_LOAD(ew_running);
    if(!seq || !xk_valid(v) || !xk_take(seq))return;
    hx_frame *r=xh_match(v->h);
    if(r)r->done=1;
    EW_STORE(hx_lock,0);
}
/* Share the exact checked decision predicate with the K diagnostic build. */
#include "xiaotai_wx_k.inc"
#undef EW_LOAD
#undef EW_STORE
