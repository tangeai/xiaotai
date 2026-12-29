/* HM camera contracts on an independent EC718HM app. One codec owner,
 * one camera lease and a bounded newest-frame queue per media generation. */
#include "air_port.h"
extern void air_link_start(void);
extern void air_link_stats(int final);
#include "xt_receiver.h"
#include "xt_system.h"
#include "tirtc_video.h"
#include "tirtc_video_format.h"
#include "device_metadata.h"
#include "calls_audio.h"
#include "liot_os.h"
#include "wx_pacing.h"
#include "media_profile.h"
#include "video_view.h"
#include "square_codec.h"
#if TIRTC_F9_WX_SQUARE_VIDEO || TIRTC_VIDEO_ENC_W!=320 || TIRTC_VIDEO_ENC_H!=240
#error "Air780EHV requires QVGA"
#endif
enum { W=320,H=240, RX_BYTES=65536, QUEUE_BYTES=48*1024, MAX_PIXELS=640*480 };
static struct {
    demo_tirtc_owner_e owner;
    tirtc_video_snapshot_t snap;
    bool wanted,wx,incoming;
    uint32_t requested;
} media;
static void *task,*wake,*rx_lock;
typedef struct {uint32_t bytes,time,generation,pts;uint8_t jpeg[RX_BYTES+32];} slot;
static slot inbox[3] __attribute__((aligned(32)));
static uint16_t decoded[MAX_PIXELS+32] __attribute__((aligned(32)));
/* At most two unique waiting pictures plus the frame owned by the
 * sole decoder. Unlock before decoding. A short reordering cushion is
 * used only after a measured gap. The callback never sleeps. */
static int pending=-1,earlier=-1,decoding=-1;
static uint32_t reports,enc_drops,rx_stale,rx_errors,rx_count;
/* Accepted TiRTC frame callbacks, independent of the LCD and decode clock. */
static struct {uint32_t first,last,gap,stalls,burst,smoothed,wire_in_bytes,last_stall;} arrival;
/* Only WeChat uses a centred square from the QVGA DMA image. The 8 Hz receive clock remains
 * independent of the 12 Hz camera/transport budget. */
enum { WX_ENCODE_W=TIRTC_F9_WX_SQUARE_SIZE, WX_ENCODE_H=TIRTC_F9_WX_SQUARE_SIZE, WX_LIVE_QUALITY=WX_Q_INITIAL, WX_PRESENT_FPS=TIRTC_F9_WX_RX_FPS, WX_PRESSURE=28*1024, WX_POST_LIMIT=32*1024 };
_Static_assert(WX_ENCODE_W==192 && WX_ENCODE_H==192,"WX square");
_Static_assert(TIRTC_F9_WX_TX_FPS==12 && WX_PRESENT_FPS==8,"Air WeChat TX/RX contract");
static struct {
    uint32_t bytes,peak_bytes,backlog,slow,gap,last,first,held,qos,send_error;
    uint32_t canceled,expired,saved_work,queue_now;
    uint32_t encode_wait,send_wait,decode_wait;
    uint32_t queue_api_errors,mem_pressure,encode_errors;
    uint32_t enc_ok,no_image_polls,send_calls,send_busy,dec_calls,dec_ok;
    uint32_t first_arrival,active_ms,camera_start;
    uint32_t first_decode,first_post,decode_total,pack_total,pack_max;
    uint32_t first_w,first_h;
    uint32_t rx_advance,tx_due_late,tx_elapsed,tx_max_lag,source_late,rx_elapsed;
    uint32_t tx_close,tx_no_data,tx_work;
    uint32_t soft_waits,short_drains,soft_missed,in_retry;
    uint32_t encode_drain,encode_block,block_time;
    uint32_t previous_used,previous_size,blocked_at,blocked_level,slow_slots;

    uint32_t watch_seq,max_rtt,max_pending,link_drop,max_loss,loss_samples;
} pace;
static wx_budget_t wb;
_Static_assert(WX_PRESENT_FPS*WX_RX_PERIOD==1000,"RX scheduler period");
void air_call_tx_quality(uint32_t *gap,uint32_t *peak,uint32_t *late,uint32_t *skipped){
    *gap=pace.gap;*peak=pace.backlog;*late=pace.slow;*skipped=enc_drops;
}
static uint32_t now(void){return xt->now_ms();}
static bool current(uint32_t generation,bool need_camera){
    liot_rtos_enter_critical();
    bool ok=media.wanted&&media.snap.generation==generation&&(!need_camera||media.snap.camera_enabled);
    liot_rtos_exit_critical();return ok;
}
static void note_drop(void){
    liot_rtos_enter_critical();media.snap.dropped_frames++;liot_rtos_exit_critical();
}
static int start(demo_tirtc_owner_e owner,uint32_t generation,bool wx,bool incoming,bool enabled){
    if(!generation||!task||!wake||!rx_lock)return -1;
    uint32_t requested=now();
    int result=0;
    liot_rtos_enter_critical();
    if(media.wanted||media.snap.active){
        result=media.wanted&&media.snap.generation==generation&&media.owner==owner&&media.wx==wx&&media.incoming==incoming?0:-3;
    }else{
        media.owner=owner;media.wanted=true;media.wx=wx;media.incoming=incoming;
        media.requested=requested;
        media.snap=(tirtc_video_snapshot_t){.active=true,.generation=generation,.camera_enabled=enabled};
        enc_drops=rx_stale=rx_errors=rx_count=0;
        memset(&arrival,0,sizeof(arrival));
    }
    liot_rtos_exit_critical();
    if(!result)liot_rtos_semaphore_release(wake);
    return result;
}
int tirtc_video_start(demo_tirtc_owner_e owner,uint32_t gen,bool wx,bool incoming){
    if(owner!=DEMO_TIRTC_OWNER_WECHAT&&owner!=DEMO_TIRTC_OWNER_DEV_CHAT)return -2;
    if(wx!=(owner==DEMO_TIRTC_OWNER_WECHAT))return -2;
    return start(owner,gen,wx,incoming,true);
}
int tirtc_video_start_live(uint32_t gen,bool enabled){return start(DEMO_TIRTC_OWNER_LIVE,gen,false,false,enabled);}
void tirtc_video_stop(uint32_t gen){
    liot_rtos_enter_critical();
    if(media.snap.generation==gen)media.wanted=false;
    liot_rtos_exit_critical();if(wake)liot_rtos_semaphore_release(wake);
}
bool tirtc_video_is_stopped(uint32_t gen){
    liot_rtos_enter_critical();
    bool done=media.snap.generation!=gen||(!media.wanted&&!media.snap.active);
    liot_rtos_exit_critical();return done;
}
void tirtc_video_get_snapshot(tirtc_video_snapshot_t *snap){
    liot_rtos_enter_critical();if(snap)*snap=media.snap;liot_rtos_exit_critical();
}
int tirtc_video_set_enabled(uint32_t gen,bool enabled){
    liot_rtos_enter_critical();
    int rc=media.wanted&&gen==media.snap.generation?0:-1;
    if(!rc)media.snap.camera_enabled=enabled;
    liot_rtos_exit_critical();if(!rc)liot_rtos_semaphore_release(wake);return rc;
}
/* rx_lock is held when consulting the arrival clock. */
static bool wx_irregular(uint32_t t){
    /* One isolated gap (e.g. first camera startup) is not jitter. */
    return media.wx&&arrival.stalls>=2u&&t-arrival.last_stall<3500u;
}
void tirtc_video_receive(uint32_t gen,const TIRTCFRAMEINFO *f,const void *bytes){
    if(!f||!bytes||!rx_lock||!current(gen,false))return;
    unsigned n=f->length;
    if(liot_rtos_mutex_lock(rx_lock,0)){note_drop();return;}
    if(!current(gen,false)){liot_rtos_mutex_unlock(rx_lock);return;}
    if(!air_video_can_receive(media.owner,f->stream_id) ||
       f->media!=TIRTC_VIDEO_JPEG||n<32||n>RX_BYTES){
        note_drop();liot_rtos_mutex_unlock(rx_lock);return;
    }
    ++rx_count;arrival.wire_in_bytes+=n;
    uint32_t received=now();
    if(rx_count==1u)arrival.first=received;
    if(earlier>=0){earlier=-1;note_drop();++rx_stale;}
    if(pending>=0){
        uint32_t dt=f->ts-inbox[pending].pts;
        if(media.wx && received-inbox[pending].time<(wx_irregular(received)?150u:25u) && dt>=20u && dt<=200u)
            earlier=pending;
        else {note_drop();++rx_stale;}
    }
    /* At most two distinct indices (decoding, earlier) are reserved. */
    pending=0;
    while(pending==decoding||pending==earlier)++pending;
    slot *s=&inbox[pending];
    s->bytes=n;s->time=received;s->generation=gen;s->pts=f->ts;
    if(rx_count>1u){
        uint32_t delta=s->time-arrival.last;
        if(delta>arrival.gap)arrival.gap=delta;
        if(delta>=250u){arrival.stalls++;arrival.last_stall=received;}
        if(delta<20u)arrival.burst++;
    }
    arrival.last=s->time;
    memcpy(s->jpeg,bytes,n);memset(s->jpeg+n,0,32);
    liot_rtos_mutex_unlock(rx_lock);
    liot_rtos_semaphore_release(wake);
}
static slot *take(void){
    if(liot_rtos_mutex_lock(rx_lock,0))return NULL;
    slot *p=NULL;
    if(pending>=0){
        uint32_t t=now();
        bool smooth=wx_irregular(t);
        /* The playout deadline already absorbs small bursts. Never add
         * another hold when a fresh JPEG is ready for this slot. */
        if(earlier>=0 && t-inbox[earlier].time<=(smooth?160u:85u)){
            decoding=earlier;
            ++arrival.smoothed;
        }else{
            if(earlier>=0){note_drop();++rx_stale;}
            decoding=pending;pending=-1;
        }
        earlier=-1;
        p=&inbox[decoding];
    }
    liot_rtos_mutex_unlock(rx_lock);
    return p;
}
/* Check lengths, dimensions and a baseline SOF before the HW decoder.
 * Reject truncated, progressive or oversized images; allow 16-byte end padding. */
static int inspect_jpeg(const uint8_t *p,unsigned n,unsigned *w,unsigned *h){
    if(!p||n<32||n>RX_BYTES||p[0]!=0xff||p[1]!=0xd8)return -1;
    unsigned end=n;
    while(end>=n-16u&&end>=3u&&(p[end-1]!=0xd9||p[end-2]!=0xff))end--;
    if(end<n-16u)return -1;
    bool sized=false;
    for(unsigned i=2;i+4<end;){
        if(p[i++]!=0xff)return -1;
        while(i<end&&p[i]==0xff)i++;
        if(i+3>=end)return -1;
        uint8_t tag=p[i++];
        unsigned len=(p[i]<<8)|p[i+1];
        if(len<2||len>end-i)return -1;
        if(tag==0xc0){
            if(sized||len<11||p[i+2]!=8)return -1;
            *h=(p[i+3]<<8)|p[i+4];*w=(p[i+5]<<8)|p[i+6];
            if(*w<8||*h<8||*w>640||*h>640||(*w)*(*h)>MAX_PIXELS||(*w&7)||(*h&7))return -1;
            unsigned components=p[i+7];
            if((components!=1&&components!=3)||len!=8+components*3)return -1;
            sized=true;
        }else if(tag==0xda)return sized&&i+len<end-2?0:-1;
        else if(tag>=0xc1&&tag<=0xcf&&tag!=0xc4)return -1;
        i+=len;
    }
    return -1;
}
/* Cancellation and expiry are independent of the hardware return code.
 * A real decoder failure must be counted even when hangup races decoding. */
typedef enum { PRESENT_TRIED, PRESENT_CANCELED, PRESENT_EXPIRED } present_state;
static int present(slot *s,bool rotate,uint32_t gen,present_state *state){
    *state=PRESENT_TRIED;
    if(!current(gen,false)){*state=PRESENT_CANCELED;return 0;}
    if(s->generation!=gen||now()-s->time>240){*state=PRESENT_EXPIRED;return 0;}
    unsigned w=0,h=0;
    if(inspect_jpeg(s->jpeg,s->bytes,&w,&h))return -2;
    const unsigned vw=media.wx?air_wx_view_side():W;
    const unsigned vh=media.wx?vw:H;
    if(!media.snap.rx_frames&&!rx_errors){
        pace.first_w=w;pace.first_h=h;
        xt->report("live.video.first_w",w);xt->report("live.video.first_h",h);
        xt->report("live.video.view_w",vw);xt->report("live.video.view_h",vh);
    }
    xt_picture_t pic={0};
    memset(decoded+MAX_PIXELS,0xa5,64);
    ++pace.dec_calls;
    uint32_t decode_start=now();
    int rc=xt_jpeg_receive(s->jpeg,s->bytes,decoded,MAX_PIXELS,&pic);
    uint32_t decoded_at=now();
    pace.decode_total+=decoded_at-decode_start;
    for(unsigned i=0;i<32;i++)if(decoded[MAX_PIXELS+i]!=0xa5a5)return -614;
    if(rc||!pic.pixels||w!=pic.w||h!=pic.h)return rc?rc:-3;
    ++pace.dec_ok;
#if AIR_SELFTEST
    if(!media.snap.rx_frames)xt->report("live.step.decoded",now());
#endif
    if(!current(gen,false)){*state=PRESENT_CANCELED;return 0;}
    /* Write the cropped picture into the clean GUI slot, outside the
     * mailbox lock. No extra 150 KiB copy while audio/RTC are active. */
    uint16_t *pixels=air_video_back_buffer();
    if(!pixels){*state=PRESENT_EXPIRED;return 0;}
    if(media.wx)air_square_view(pixels,pic.pixels,w,h,rotate,vw);
    else air_video_fit(pixels,pic.pixels,w,h,rotate);
    if(!current(gen,false)){*state=PRESENT_CANCELED;return 0;}
    uint32_t post_at=now(),pack_ms=post_at-decoded_at;
    pace.pack_total+=pack_ms;
    if(pack_ms>pace.pack_max)pace.pack_max=pack_ms;
    air_video_stamp(s->time,decode_start,decoded_at,post_at);
    rc=tirtc_ui_publish_frame(pixels,vw,vh);
    if(!rc&&!media.snap.rx_frames){
        pace.first_decode=decoded_at-media.requested;
        pace.first_post=post_at-media.requested;
    }
#if AIR_SELFTEST
    if(!media.snap.rx_frames)xt->report("live.step.posted",now());
#endif
    if(!rc){
        liot_rtos_enter_critical();++media.snap.rx_frames;media.snap.decode_ms=(pic.decode_us+500u)/1000u;liot_rtos_exit_critical();
    }
    return rc;
}
#if AIR_SELFTEST
extern bool air_local_loop(uint32_t);
#endif
/* Keep room for voice and ACKs. The active connection can carry bytes
 * unrelated to video. Detect growth before applying additional delay. */
static bool defer_capture(demo_tirtc_owner_e owner,uint32_t gen,uint32_t *retry_ms){
#if AIR_SELFTEST
    if(air_local_loop(gen))return false;
#endif
#if TIRTC_F9_CALL_AUDIO_QOS
    if(calls_audio_video_should_defer(owner,gen)){pace.qos++;return true;}
#endif
    size_t used=0;
    if(demo_tirtc_get_send_buffer_used(owner,gen,&used)){pace.queue_api_errors++;return true;}
    if(used>pace.backlog)pace.backlog=used;
    pace.queue_now=used;
    /* Advance the queue model only once for each accepted JPEG. A high
     * constant offset is possible, so a nonzero total alone is not a stall.
     * At least two undrained JPEG writes are needed before pacing changes.
     * A falling queue grants immediate credit. Never accumulate capture work. */
    if(pace.previous_size){
        if(pace.previous_size>=1024u&&used>pace.previous_used+pace.previous_size/2u)
            ++pace.slow_slots;
        else pace.slow_slots=0;
        pace.previous_size=0;
        if(pace.slow_slots>=2u&&used>7168u){
            pace.blocked_at=now();
            pace.blocked_level=used;
        }
    }
    if(pace.blocked_level&&used+800u<pace.blocked_level){
        pace.blocked_level=pace.slow_slots=0;
        if(pace.in_retry){pace.short_drains++;pace.in_retry=0;}
    }
    /* Two pictures may be queued while the radio batches packets.
     * Revisit just that capture slot for <=36 ms, without a DMA lease,
     * sleeping in the callback, or postponing an RX or audio job. The
     * original hard limit and sustained-block behavior remain intact. */
    uint32_t age=now()-pace.blocked_at;
    if(pace.blocked_level&&used<19200u&&age<36u){
        if(!pace.in_retry){pace.in_retry=1;pace.soft_waits++;}
        /* If two real drains have already been observed on this call,
         * spend a known encode interval doing the one scheduled JPEG.
         * The byte gate below must see actual progress before send.
         * Back off for 1.2 s after a failed overlap. No DMA slot or
         * compressed image is retained between iterations. */
        if(pace.short_drains>=2u && pace.tx_work>=16u &&
           (!pace.encode_block || now()-pace.block_time>=1200u))return false;
        *retry_ms=age<24u?12u:36u-age;
        return false;
    }
    if(pace.in_retry){pace.in_retry=0;pace.soft_missed++;}
    if(used>=WX_PRESSURE || (pace.blocked_level&&age<260u)){
        pace.held++;return true;
    }
    return false;
}
/* Device calls and web subscriptions do not use the WeChat rate estimator.
 * Drop a due capture before it consumes the codec if speech or a queued
 * image is still draining. A second check at submission covers races. */
static bool defer_peer_image(demo_tirtc_owner_e owner,uint32_t gen){
#if AIR_SELFTEST
    if(air_local_loop(gen))return false;
#endif
    if(calls_audio_video_should_defer(owner,gen)){pace.qos++;return true;}
    size_t used=0;
    if(demo_tirtc_get_send_buffer_used(owner,gen,&used)){pace.queue_api_errors++;return true;}
    if(used>pace.backlog)pace.backlog=used;
    if(used>=QUEUE_BYTES/2u){pace.held++;return true;}
    return false;
}
static bool send_picture(demo_tirtc_owner_e owner,uint32_t gen,bool wx,const xt_jpeg_t *j,uint32_t stamp){
    if(!j||!j->data||!j->size||j->size>QUEUE_BYTES||j->w!=(wx?WX_ENCODE_W:W)||j->h!=(wx?WX_ENCODE_H:H)||!current(gen,true))return false;
    size_t used=0;
#if AIR_SELFTEST
    bool local=air_local_loop(gen);
    if(!local){
#endif
    if(liot_xPortGetFreeHeapSize()<200u*1024u+j->size||
       liot_xPortGetMaximumFreeBlockSize()<32768u){pace.mem_pressure++;return false;}
    if(demo_tirtc_get_send_buffer_used(owner,gen,&used)){pace.queue_api_errors++;return false;}
    if(!current(gen,true))return false;
    if(used>pace.backlog)pace.backlog=used;
    pace.queue_now=used;
    if(wx && pace.in_retry && pace.blocked_level){
        pace.in_retry=0;
        if(used+800u>=pace.blocked_level){
            pace.soft_missed++;pace.held++;
            pace.encode_block++;pace.block_time=now();
            return false;
        }
        pace.blocked_level=pace.slow_slots=0;
        pace.short_drains++;pace.encode_drain++;
    }
    unsigned limit=wx?WX_POST_LIMIT:QUEUE_BYTES;
    if(j->size>limit||used>limit-j->size){pace.held++;return false;}
#if TIRTC_F9_CALL_AUDIO_QOS
    if(calls_audio_video_should_defer(owner,gen)){pace.qos++;return false;}
#endif
#if AIR_SELFTEST
    }
#endif
    TIRTCFRAMEINFO frame={0};
    frame.stream_id=air_video_stream(owner);frame.flags=TIRTC_FRAME_FLAG_KEY_FRAME;
    frame.media=TIRTC_VIDEO_JPEG;frame.ts=stamp;frame.length=j->size;
#if AIR_SELFTEST
    if(local)tirtc_video_receive(gen,&frame,j->data);
    else
#endif
    {
        uint32_t started=now();
        ++pace.send_calls;
        int sent=demo_tirtc_send_video(owner,gen,&frame,(void *)j->data);
        uint32_t dt=now()-started;
        if(dt>pace.send_wait)pace.send_wait=dt;
        if(sent<=0){
            if(sent==TIRTC_E_BUSY)++pace.send_busy;
            pace.send_error++;return false;
        }
    }
    uint32_t done=now();
    if(pace.last&&done-pace.last>pace.gap)pace.gap=done-pace.last;
    if(!pace.first)pace.first=done;
    if(done-stamp>160u)pace.slow++;
    pace.last=done;pace.bytes+=j->size;
    if(wx){pace.previous_size=j->size;pace.previous_used=used;wx_admitted(&wb,done);}
    if(j->size>pace.peak_bytes)pace.peak_bytes=j->size;
    liot_rtos_enter_critical();
    ++media.snap.tx_frames;
    media.snap.capture_ms=j->queue_us/1000;
    media.snap.encode_ms=(j->scale_us+j->encode_us+500u)/1000u;
    liot_rtos_exit_critical();return true;
}
/* The optional monitor adds a callback only on the cloud path.
 * Keep the connected and loopback media paths identical by default. */
#ifndef AIR_WX_SEND_MONITOR
#define AIR_WX_SEND_MONITOR 0
#endif
static void sample_link(void){
#if AIR_ONLINE && AIR_WX_SEND_MONITOR
    if(!media.wx)return;
    demo_tirtc_video_send_stats_t net={0};
    if(demo_tirtc_get_video_send_stats(media.owner,media.snap.generation,&net) ||
       !net.available || net.stale || (pace.watch_seq && pace.watch_seq==net.event_seq))return;
    pace.watch_seq=net.event_seq;
    if(net.rtt_ms>pace.max_rtt)pace.max_rtt=net.rtt_ms;
    if(net.pending_wait_ms>pace.max_pending)pace.max_pending=net.pending_wait_ms;
    if(net.dropped_pending_frames>pace.link_drop)pace.link_drop=net.dropped_pending_frames;
    if(net.loss_available){
        pace.loss_samples++;
        if(net.loss_rate_ppm>pace.max_loss)pace.max_loss=net.loss_rate_ppm;
    }
#endif
}
static void video_counts(void){
    tirtc_video_snapshot_t s;tirtc_video_get_snapshot(&s);
    tirtc_ui_video_stats_t u;tirtc_ui_video_stats(&u);
    xt->report("live.video.tx",s.tx_frames);xt->report("live.video.in",rx_count);
    xt->report("live.video.rx",s.rx_frames);xt->report("live.video.lcd",u.lcd_frames);
    xt->report("live.video.tx_skip",enc_drops);xt->report("live.video.rx_err",rx_errors);
    xt->report("live.video.stale",rx_stale);xt->report("live.video.at",now());
    if(media.wx){
        xt->report("live.video.queue_now",pace.queue_now);
        xt->report("live.video.q_now",wb.q);xt->report("live.video.byte_count",pace.bytes);
        xt->report("live.video.screen",air_call_screen_count());
        if(rx_count)xt->report("live.video.in_age",now()-arrival.last);
    }
}
/* Absolute deadlines avoid accumulating the duration of every encode or
 * decode. Never emit a burst after the camera or the connection stalls. */
/* The HM clock carries the fractional milliseconds (83,83,84) and
 * handles tick wrap. Avoid catch-up bursts after a long scheduling delay. */
static uint32_t next_send(uint32_t *phase,uint32_t actual,unsigned fps,unsigned *carry,bool blocked){
    uint32_t lag=actual-*phase;
    if(blocked || lag>=165u){*phase=actual;*carry=0;}
    else if(lag>75u)*phase=actual-75u;
    /* Stay on the same clock and discard any stale fractional remainder
     * when the denominator changes. No queued catch-up frame is sent. */
    if(wb.limit && wb.limit<fps)fps=wb.limit;
    tirtc_video_rate_t clock={.next=*phase,.remainder=*carry};
    tirtc_video_rate_advance_at(&clock,actual,fps);
    *phase=clock.next;*carry=clock.remainder;
    /* A GC032A frame takes about 65 ms. When the previous iteration
     * has been pre-empted, a 70 ms poll floor can claim EVERY picture
     * just before the next DMA completion. Preserve fractional phase and
     * let the camera, not queued work, set the short recovery interval.
     * Keep the full guard when a queue is growing, or with no capture work. */
    bool draining=pace.queue_now<=22528u&&!pace.slow_slots&&!pace.blocked_level;
    uint32_t floor=!blocked&&draining&&pace.tx_work>=10u?55u:70u;
    return (int32_t)(clock.next-actual)<(int32_t)floor?actual+floor:clock.next;
}
static uint32_t due_after(uint32_t last,uint32_t actual,unsigned period){
    uint32_t next=last+period;
    return (int32_t)(next-actual)<(int32_t)(period/2u)?actual+period:next;
}
/* Same base contract as 0.6.59. Re-open only after send() returned and
 * the camera lease is back. This keeps the physical sensor, DMA, audio,
 * UI copy and transport alive. The camera gate remains set during open.
 * Never call into the codec from the network callback. */
static int wx_reconfigure(uint32_t gen,unsigned q){
    if(!q || !current(gen,true))return 0;
    if(liot_xPortGetFreeHeapSize()<256u*1024u||liot_xPortGetMaximumFreeBlockSize()<65536u)return 0;
    uint32_t began=now();
    int error=air_square_open(WX_ENCODE_W,WX_ENCODE_H,q);
    if(error){
        wb.failed++;
        if(!current(gen,false))return 0;
        error=air_square_open(WX_ENCODE_W,WX_ENCODE_H,wb.q);
        if(!error)wb.fallback++;
    }else{
        wb.q=q;wb.changes++;wb.q_at=now();
        if(q<wb.min_q)wb.min_q=q;
        if(q>wb.max_q)wb.max_q=q;
    }
    uint32_t duration=now()-began;
    if(duration>wb.max_update_ms)wb.max_update_ms=duration;
    return error;
}
/* One owner for both JPEG contexts. Give RX the first turn after a
 * pause and whenever its playout deadline is already late. An expired
 * or cancelled session is never resumed by the second half of a turn. */
static int service_rx(uint32_t gen,bool wx,bool incoming,uint32_t entered,
                      uint32_t *rx,uint32_t *rx_phase,uint32_t lead){
    if((int32_t)(now()-*rx)<-(int32_t)lead||tirtc_ui_video_frame_waiting())return 0;
    slot *frame=take();
    if(!frame)return 0;
    uint32_t began=now();
    if(lead&&(int32_t)(began-*rx)<0)++pace.rx_advance;
    if(!media.snap.rx_frames&&!rx_errors)xt->report("live.video.first_bytes",frame->bytes);
    if(!pace.first_arrival)pace.first_arrival=began-media.requested+1u;
    present_state outcome;
    xt_trace_point(14,now()-entered,media.snap.tx_frames,media.snap.rx_frames);
    int z=present(frame,wx&&!incoming,gen,&outcome);
    uint32_t took=now()-began;
    pace.rx_elapsed+=took;
    if(took>pace.decode_wait)pace.decode_wait=took;
    if(outcome==PRESENT_CANCELED)return 0;
    if(outcome==PRESENT_EXPIRED){pace.expired++;note_drop();}
    if(z){if(!rx_errors)xt->report("live.video.first_err",z);++rx_errors;note_drop();if(z==-614)return z;}
    /* A bad frame never gets a 125 ms display slot at start-up. */
    if(wx && !media.snap.rx_frames && (z||outcome==PRESENT_EXPIRED)){
        *rx=now();
    }else *rx=wx?wx_receive_next(&wb,rx_phase,began,began-frame->time):
                  due_after(*rx,began,1000u/TIRTC_VIDEO_DUPLEX_FPS);
    return 0;
}
static void wx_final_stats(void){
#define WX_COUNTER(label,value) xt->report("live.video." label,(int)(value))
    WX_COUNTER("q_end",wb.q);WX_COUNTER("q_min",wb.min_q);WX_COUNTER("q_max",wb.max_q);
    WX_COUNTER("q_changes",wb.changes);WX_COUNTER("q_failure",wb.failed);
    WX_COUNTER("q_fallback",wb.fallback);WX_COUNTER("q_ms",wb.max_update_ms);
    WX_COUNTER("jpeg_goal",wb.goal);WX_COUNTER("jpeg_in_band",wb.band);
    WX_COUNTER("jpeg_over",wb.over);WX_COUNTER("jpeg_max",wb.encoded_max);
    WX_COUNTER("jpeg_sum",wb.total);WX_COUNTER("jpeg_count",wb.count);
    WX_COUNTER("rx_age_total",wb.rx_age_sum);WX_COUNTER("rx_age_max",wb.rx_age_max);
    WX_COUNTER("rx_late",wb.rx_slow);WX_COUNTER("rx_gap",wb.rx_max);
    WX_COUNTER("tx_early",wb.tx_fast);WX_COUNTER("tx_late",wb.tx_slow);
    WX_COUNTER("tx_min",wb.tx_floor);
    WX_COUNTER("q_sum",wb.q_sum);WX_COUNTER("at_min",wb.at_min);
    WX_COUNTER("detail",wb.detailed);WX_COUNTER("reduce",wb.reductions);
    WX_COUNTER("recover",wb.upgrades);WX_COUNTER("soft_wait",pace.soft_waits);
    WX_COUNTER("short_drain",pace.short_drains);WX_COUNTER("soft_miss",pace.soft_missed);
    WX_COUNTER("enc_drain",pace.encode_drain);WX_COUNTER("enc_block",pace.encode_block);
    WX_COUNTER("at_q20",wb.q20);WX_COUNTER("rate_cut",wb.reduced);
    WX_COUNTER("at_nine",wb.at_9fps);WX_COUNTER("rate_adjust",wb.changes_fps);
    WX_COUNTER("rx_advance",pace.rx_advance);WX_COUNTER("due_late",pace.tx_due_late);
    WX_COUNTER("max_lag",pace.tx_max_lag);WX_COUNTER("source_late",pace.source_late);
    WX_COUNTER("tx_work",pace.tx_elapsed);WX_COUNTER("rx_work",pace.rx_elapsed);
    WX_COUNTER("guard_hits",pace.tx_close);WX_COUNTER("empty_polls",pace.tx_no_data);
#undef WX_COUNTER
}
/* Stagger the incoming renderer and sensor power-up. Audio and inbound
 * pictures run immediately. Do not poll a disabled camera or accumulate TX. */
#ifndef AIR_WX_START_MS
#define AIR_WX_START_MS 140u
#endif
static void session(uint32_t gen,demo_tirtc_owner_e owner,bool wx,bool incoming){
    const xt_video_t *v=xt->video;
    const xiaotai_board_camera_adapter_t *c=xt->camera;
    air_call_screen_reset();
    memset(&pace,0,sizeof(pace));
    air_reporting_video=1;
    if(wx)air_link_start();
    const uint32_t entered=now();
    wx_budget_init(&wb,entered);
#if AIR_ONLINE && AIR_WX_SEND_MONITOR
    if(wx)xt->report("live.video.monitor",demo_tirtc_video_send_monitor_start(owner,gen,1));
#endif
    xt_trace_point(10,0,0,0);
    const unsigned width=wx?WX_ENCODE_W:W,height=wx?WX_ENCODE_H:H;
    const unsigned quality=wx?WX_LIVE_QUALITY:TIRTC_VIDEO_JPEG_QUALITY;
    int rc=wx?air_square_open(width,height,quality):v->open(width,height,quality);
    xt_trace_point(11,now()-entered,0,0);
    bool camera=false;
    unsigned rate=air_target_fps(owner);
    uint32_t tx=now(),rx=tx,tx_phase=tx,rx_phase=tx;
    unsigned carry=0;
    reports=tx;
    const unsigned warm_ms=wx&&!AIR_SELFTEST?AIR_WX_START_MS:0;
    const uint32_t begin=tx;
    uint32_t poll_at=tx;
    xt->report("live.video.owner",owner);
    xt->report("live.video.wx",wx);xt->report("live.video.incoming",incoming);
    xt->report("live.video.target",rate);
    xt->report("live.video.tx_w",width);xt->report("live.video.tx_h",height);
    xt->report("live.video.tx_quality",quality);
    if(wx)xt->report("live.video.rx_target",WX_PRESENT_FPS);
    while(!rc&&current(gen,false)){
        uint32_t elapsed=now()-begin;
        if(wx&&now()-poll_at>=1000u){poll_at=now();sample_link();}
        bool on=elapsed>=warm_ms&&current(gen,true);
        if(on&&!camera){
            /* Drain a ready first picture before a synchronous sensor open.
             * Audio has already acquired the stream and keeps priority. */
            if(wx&&!media.snap.rx_frames){
                rc=service_rx(gen,true,incoming,entered,&rx,&rx_phase,0);
                if(rc||!current(gen,false))break;
                if(!current(gen,true))continue;
            }
            xt_trace_point(12,now()-entered,media.snap.tx_frames,media.snap.rx_frames);
            /* Apply the mounting angle once, for all three camera owners. */
            rc=xt_camera_start_oriented(AIR_CAM_ANGLE);
            xt_trace_point(13,now()-entered,media.snap.tx_frames,media.snap.rx_frames);camera=!rc;
            tx_phase=tx=now();carry=0;pace.camera_start=tx;wb.tx_started=0;
            xt->report("live.video.camera",rc);if(rc)break;
        }else if(!on&&camera){
            pace.active_ms+=now()-pace.camera_start;
            c->stop(c->context);camera=false;
        }
        if(!current(gen,false))break;
        liot_rtos_enter_critical();media.snap.ready=true;liot_rtos_exit_critical();
        uint32_t turn=now();
        /* When an encode would straddle the receive deadline, allow a
         * ready JPEG to go first by at most half the last encode (25 ms
         * cap). The 125 ms phase stays anchored. No decode if empty, no
         * earlier than the 95 ms minimum and no delay to the first JPEG. */
        uint32_t lead=0;
        if(wx&&on&&wb.rx_started&&wb.tx_started&&(int32_t)(turn-tx)>=0 &&
           turn-wb.last_rx>=WX_RX_MIN && pace.tx_work>=16u){
            lead=pace.tx_work/2u;
            if(lead>25u)lead=25u;
        }
        if(owner!=DEMO_TIRTC_OWNER_LIVE){
            rc=service_rx(gen,wx,incoming,entered,&rx,&rx_phase,lead);
            if(rc||!current(gen,false))break;
        }
        bool no_frame=false;
        if(on&&(int32_t)(now()-tx)>=0&&current(gen,true)){
            uint32_t start_ms=now();xt_jpeg_t j={0};
            xt_trace_point(15,now()-entered,media.snap.tx_frames,media.snap.rx_frames);
            uint32_t retry_ms=0;
            bool deferred=wx?defer_capture(owner,gen,&retry_ms):defer_peer_image(owner,gen);
            if(retry_ms){
                tx=now()+retry_ms;
                goto service_display;
            }
            if(deferred)pace.saved_work++;
            int code=deferred?0:(wx?air_square_encode(&j):v->encode(&j));
            /* A code of 1 means there is no new DMA frame yet, so this
             * poll neither consumes an encode attempt nor advances TX. */
            if(code==1){++pace.no_image_polls;no_frame=true;}
            if(wx&&!deferred&&!code){
                uint32_t lag=start_ms-tx;
                if(lag>pace.tx_max_lag)pace.tx_max_lag=lag;
                if(lag>=20u)pace.tx_due_late++;
                if(j.queue_us>=40000u)pace.source_late++;
                pace.tx_work=now()-start_ms;
            }
            if(!deferred&&!code)++pace.enc_ok;
            uint32_t took=now()-start_ms;
            if(took>pace.encode_wait)pace.encode_wait=took;
            if(code!=1){
                if(!deferred&&!media.snap.tx_frames)xt->report("live.video.first_enc",code?code:(int)j.size);
                tx=wx?next_send(&tx_phase,start_ms,rate,&carry,deferred||code):
                      due_after(tx,start_ms,(1000u+rate-1)/rate);
                xt_trace_point(16,now()-entered,media.snap.tx_frames,media.snap.rx_frames);
                bool sent=!deferred&&!code&&send_picture(owner,gen,wx,&j,start_ms-j.queue_us/1000u);
                if(!sent){++enc_drops;note_drop();}
                if(wx&&sent){
                    /* Bound close submissions when a long SDK call returns.
                     * The guard applies before acquiring the next DMA lease. */
                    /* A capture already costs ~25-40 ms. Adding 38 ms
                     * after the full encode and socket call can consume
                     * more than the 83/83/84 ms slot. Keep most of that
                     * slack available unless the queue is filling. */
                    bool draining=pace.queue_now<=22528u&&!pace.slow_slots&&!pace.blocked_level;
                    uint32_t rest=draining&&pace.tx_work>=10u?14u:38u;
                    if((int32_t)(tx-wb.tx_prev)<(int32_t)rest){
                        tx=wb.tx_prev+rest;pace.tx_close++;
                    }
                }
                if(wx&&!deferred&&!code)pace.tx_elapsed+=now()-start_ms;
                if(code)pace.encode_errors++;
                if(code==-608){rc=code;break;}
                if(wx&&!deferred&&!code){
                    uint32_t old_limit=wb.limit;
                    wb.waits=pace.soft_waits-pace.encode_drain;wb.speech=pace.qos;
                    unsigned q=wx_measure(&wb,j.size,pace.queue_now,pace.held,now());
                    if(old_limit!=wb.limit)carry=0;
                    if(q){
                        int e=wx_reconfigure(gen,q);
                        if(e){rc=e;break;}
                    }
                }
            }
        }
service_display:
        if(wx && owner!=DEMO_TIRTC_OWNER_LIVE &&
           (int32_t)(now()-rx)>=0 && current(gen,false)){
            rc=service_rx(gen,true,incoming,entered,&rx,&rx_phase,0);
            if(rc)break;
        }
#if AIR_SELFTEST
        static unsigned before;
        if(now()-before>250u&&media.snap.tx_frames<35u){
            before=now();xt->report("live.step.sent",media.snap.tx_frames);
        }
#endif
        /* Capture the start and any early transport stall at 3 s intervals.
         * Thereafter retain at most seven more samples plus exact final
         * counters. USB output is gated until disconnect on this board. */
        if(elapsed<100000u && now()-reports>=(elapsed<16000u?3000u:12000u)){
            reports=now();video_counts();if(wx)air_link_stats(0);
        }
        xt_trace_point(17,now()-entered,media.snap.tx_frames,media.snap.rx_frames);
        unsigned wait_ms=5;
        if(wx&&on){
            int32_t left=tx-now();
            if(no_frame){pace.tx_no_data++;wait_ms=2;}
            else if(left<5)wait_ms=left>1?(unsigned)left:1u;
        }
        /* Do not sleep through the 125 ms display deadline just because
         * capture still has time left. Keep the overdue idle poll bounded. */
        if(wx){
            int32_t left=(int32_t)(rx-now());
            if(left>0 && (unsigned)left<wait_ms)wait_ms=(unsigned)left;
        }
        liot_rtos_semaphore_wait(wake,wait_ms);
    }
    const uint32_t finished=now();
    if(camera)pace.active_ms+=finished-pace.camera_start;
    xt_trace_point(18,finished-entered,media.snap.tx_frames,media.snap.rx_frames);
    if(camera)c->stop(c->context);
    if(wx)air_square_close();
    v->close();
    xt_trace_point(19,now()-entered,media.snap.tx_frames,media.snap.rx_frames);
    if(wx){
        const air_video_totals_t totals={
            .incoming=incoming,.ms=finished-entered,.tx=media.snap.tx_frames,.rx=media.snap.rx_frames,
            .in=rx_count,.net_gap=arrival.gap,.net_stalls=arrival.stalls,.net_burst=arrival.burst,
            .stale=rx_stale,.expired=pace.expired,.rx_err=rx_errors,.tx_gap=pace.gap,
            .tx_work=pace.tx_elapsed,.tx_skip=enc_drops,.rx_gap=wb.rx_max,.rx_work=pace.rx_elapsed,
            .dec_work=pace.decode_total,.pack_work=pace.pack_total,
            .first_in=rx_count?arrival.first-media.requested:0,
            .first_take=pace.first_arrival?pace.first_arrival-1u:0,
            .first_dec=pace.first_decode,.first_post=pace.first_post,.first_w=pace.first_w,.first_h=pace.first_h,
            .rx_bytes=arrival.wire_in_bytes,.tx_peak=pace.backlog,.tx_late=pace.slow,
            .tx_err=pace.send_error,.tx_send_ms=pace.send_wait};
        air_video_finish(&totals,media.requested);
    }
    /* One close-time snapshot. Do not log for every JPEG or store media. */
    xt->report("live.video.ms",finished-entered);
    xt->report("live.video.cam_ms",pace.active_ms);
    xt->report("live.video.enc_ok",pace.enc_ok);
    xt->report("live.video.wait_poll",pace.no_image_polls);
    xt->report("live.video.send_calls",pace.send_calls);
    xt->report("live.video.send_busy",pace.send_busy);
    xt->report("live.video.dec_calls",pace.dec_calls);
    xt->report("live.video.dec_ok",pace.dec_ok);
    xt->report("live.video.shown",air_call_screen_count());
    if(rx_count)xt->report("live.video.first_in",arrival.first-media.requested);
    if(pace.first_arrival)xt->report("live.video.first_take",pace.first_arrival-1u);
    if(media.snap.rx_frames){
        xt->report("live.video.first_dec",pace.first_decode);
        xt->report("live.video.first_post",pace.first_post);
        xt->report("live.video.decode_work",pace.decode_total);
        xt->report("live.video.pack_work",pace.pack_total);
        xt->report("live.video.pack_max",pace.pack_max);
    }
    air_call_screen_stats(media.requested);
    xt->report("live.video.bytes",pace.bytes);
    xt->report("live.video.received_bytes",arrival.wire_in_bytes);
    xt->report("live.video.peak_jpeg",pace.peak_bytes);
    xt->report("live.video.backlog",pace.backlog);
    xt->report("live.video.held",pace.held);
    xt->report("live.video.slow",pace.slow);
    xt->report("live.video.tx_gap",pace.gap);
    xt->report("live.video.qos",pace.qos);
    xt->report("live.video.pre_skip",pace.saved_work);
    xt->report("live.video.send_error",pace.send_error);
    xt->report("live.video.queue_error",pace.queue_api_errors);
    xt->report("live.video.memory_skip",pace.mem_pressure);
    xt->report("live.video.enc_error",pace.encode_errors);
    xt->report("live.video.canceled",pace.canceled);
    xt->report("live.video.expired",pace.expired);
    xt->report("live.video.window",pace.last-pace.first);
    xt->report("live.video.smooth",arrival.smoothed);
    xt->report("live.video.dec_ms",pace.decode_wait);
    xt->report("live.video.enc_ms",pace.encode_wait);
    xt->report("live.video.send_ms",pace.send_wait);
    if(wx)wx_final_stats();
    if(pace.watch_seq){
        xt->report("live.video.event",pace.watch_seq);
        xt->report("live.video.rtt",pace.max_rtt);
        xt->report("live.video.pending_ms",pace.max_pending);
        xt->report("live.video.remote_drop",pace.link_drop);
        if(pace.loss_samples)xt->report("live.video.loss_ppm",pace.max_loss);
    }
    xt->report("live.video.net_gap",arrival.gap);
    xt->report("live.video.net_stalls",arrival.stalls);
    xt->report("live.video.net_burst",arrival.burst);
    if(owner!=DEMO_TIRTC_OWNER_LIVE)tirtc_ui_publish_frame(NULL,0,0);
    video_counts();if(wx)air_link_stats(1);xt->report("live.video.stop",rc);
    air_reporting_video=0;
    liot_rtos_mutex_lock(rx_lock,LIOT_WAIT_FOREVER);pending=earlier=decoding=-1;
    memset(inbox,0,sizeof(inbox));liot_rtos_mutex_unlock(rx_lock);
    memset(decoded,0,sizeof(decoded));
    liot_rtos_enter_critical();
    media.wanted=false;media.snap.active=false;media.snap.ready=false;media.snap.camera_enabled=false;media.snap.error=rc;
    liot_rtos_exit_critical();
}
static void worker(void *ctx){
    (void)ctx;
    for(;;){
        liot_rtos_semaphore_wait(wake,LIOT_WAIT_FOREVER);
        liot_rtos_enter_critical();
        bool pending_start=media.snap.active;
        uint32_t gen=media.snap.generation;demo_tirtc_owner_e owner=media.owner;
        bool wx=media.wx,incoming=media.incoming;
        liot_rtos_exit_critical();
        if(pending_start)session(gen,owner,wx,incoming);
    }
}
int tirtc_video_start_service(void){
    if(task)return 0;
    if(!wake&&liot_rtos_semaphore_create(&wake,0))return -1;
    if(!rx_lock&&liot_rtos_mutex_create(&rx_lock))return -1;
    return liot_rtos_task_create(&task,20*1024,10,"air_video",worker,NULL);
}
