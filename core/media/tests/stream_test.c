// SPDX-License-Identifier: MIT
/* Real codec and worker pipeline with simulated physical devices. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "xiaotai/stream.h"
#include "xiaotai/media_frame.h"
#include "../stream/frame_input.h"
#include "../stream/black_h264.h"
#include "av_driver.h"
#include "xiaotai/port/os.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/integrated_av.h"

/* This isolated stream fixture has no decoder attached. */
int xt_ingest_jpeg(uint32_t generation,uint32_t stamp,const void *data,size_t n)
{
    (void)generation; (void)stamp; (void)data; (void)n;
    assert(!"unexpected image");
    return -EINVAL;
}

static atomic_int writes, opens, closes, fail_open, cameras, mic, flushes;
static atomic_bool hold_open, hold_write, writing;
static int start(void)
{
    if (atomic_load(&fail_open)) return -EBUSY;
    for (int i=0;i<1000 && hold_open;++i) xiaotai_delay_ms(3);
    assert(!hold_open);
    ++opens;
    return 0;
}
static atomic_int restore_error;
static int stop(void) { ++closes; return atomic_exchange(&restore_error, 0); }
static int flush(void) { ++flushes; return 0; }
static atomic_int sink_level, sink_peak;
static int set_volume(int v)
{
    if (v<0 || v>100) return -EINVAL;
    atomic_store(&sink_level,v);
    return 0;
}
static int pcm(int16_t *p, size_t cap, xt_audio_meta_t *info, int detect)
{
    (void)detect;
    assert(cap >= 320);
    xiaotai_delay_ms(20);
    int block = atomic_fetch_add(&mic, 1);
    *info = (xt_audio_meta_t){.pts_us=(uint64_t)xiaotai_time_us(), .samples=320};
    for (int i = 0; i < 320; ++i) p[i] = ((i + block) % 40 > 20) ? 17000 : -17000;
    return 0;
}
static int play(const int16_t *p, unsigned n, int gain, int ms)
{
    (void)gain;
    assert(p && n <= 320 && ms <= 100);
    if (hold_write) {
        writing=true;
        for (int i=0;i<2000 && hold_write;++i) xiaotai_delay_ms(1);
        assert(!hold_write);
    }
    int peak=0;
    for (unsigned i=0;i<n;++i) {
        int magnitude=p[i]<0?-(int)p[i]:p[i];
        if (magnitude>peak) peak=magnitude;
    }
    atomic_store(&sink_peak,peak);
    ++writes;
    return 0;
}
static int portrait(void) { return 1; }
static atomic_int camera_starts,starve_at,starve_forever,hold_close,closing_camera;
static atomic_int camera_step;
static atomic_bool requested_after_loss;
static int camera(int four_three)
{
    assert(four_three);
    ++camera_starts;
    ++cameras;
    return 0;
}
static void camera_stop(void)
{
    if (hold_close) {
        closing_camera=1;
        for (int i=0;i<1000 && hold_close;i++) xiaotai_delay_ms(3);
        assert(!hold_close);
    }
    --cameras;
}
static int video(uint8_t *dst, size_t cap, xt_video_meta_t *out, int key)
{
    assert(cap >= 32);
    xiaotai_delay_ms(18);
    if (starve_forever || camera_starts==starve_at) return -EAGAIN;
    int step=camera_step;
    if (step) {
        /* No frame, consumed-but-lost frame, dependent picture and
         * finally the requested recovery point are distinct results. */
        if (step==2 || step==6) return -EAGAIN;
        if (step==3) { camera_step=4; return -EOVERFLOW; }
        if (step>=4 && key) requested_after_loss=true;
        if (step==5 && !requested_after_loss) return -EAGAIN;
        memset(dst,step,32);
        *out=(xt_video_meta_t){.size=32,.pts_us=(uint64_t)xiaotai_time_us(),.key=step!=4};
        ++camera_step;
        return 0;
    }
    memset(dst, 0x59, 32);
    *out = (xt_video_meta_t){.size=32, .pts_us=(uint64_t)xiaotai_time_us(), .key=true};
    return 0;
}
const xt_av_ops_t *xt_port_av(void)
{
    static const xt_av_ops_t io = {.open=start,.close=stop,.volume=set_volume,.read=pcm,.write=play,
        .flush=flush,.video_portrait=portrait,.video_open=camera,.video_close=camera_stop,.video=video};
    return &io;
}
const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static const xiaotai_board_ops_t b = {.audio_input=xt_integrated_mic,
        .audio_output=xt_integrated_speaker,.camera=xt_integrated_camera};
    return &b;
}
static void wait_phase(xt_stream_phase_t wanted)
{
    for (int i=0; i<500 && xt_stream_phase()!=wanted; ++i) xiaotai_delay_ms(4);
    assert(xt_stream_phase()==wanted);
}
/* No frame pointer escapes a synchronous callback. Retain a test-owned
 * copy so the producer is free to reuse its storage immediately. */
static unsigned char copy[256 * 1024];
static xiaotai_media_frame_t taken;
static unsigned received;
static uint32_t expected_generation;
static xiaotai_frame_result_t next_result;
static xiaotai_frame_result_t consume(uint64_t generation,const xiaotai_media_frame_t *frame)
{
    assert(generation==expected_generation && frame && frame->data && frame->size && frame->size<=sizeof copy);
    ++received;
    memcpy(copy,frame->data,frame->size);
    taken=*frame;
    taken.data=copy;
    return next_result;
}
static xiaotai_media_frame_t take(bool picture)
{
    unsigned previous=received;
    for (int i=0; i<500; ++i) {
        xiaotai_frame_result_t rc=xiaotai_media_take(expected_generation,
            picture ? XIAOTAI_FRAME_VIDEO : XIAOTAI_FRAME_AUDIO,consume);
        if (received!=previous) {
            assert(received==previous+1 && rc==next_result);
            assert(picture ? taken.format==XIAOTAI_FRAME_H264 : !taken.key);
            return taken;
        }
        assert(rc==XIAOTAI_FRAME_AGAIN);
        xiaotai_delay_ms(4);
    }
    assert(!"missing outgoing frame");
    return (xiaotai_media_frame_t){0};
}
static void realtime_pressure(void)
{
    const xt_stream_config_t cfg={.generation=44,.volume=30};
    assert(!xt_stream_begin(&cfg));
    wait_phase(XT_STREAM_READY);
    unsigned char data[160]={0};
    xiaotai_media_frame_t frame={.data=data,.size=sizeof data,.format=XIAOTAI_FRAME_PCMA};
    hold_write=true;
    assert(xiaotai_media_submit(44,&frame)==XIAOTAI_FRAME_OK);
    for (int i=0;i<500 && !writing;++i) xiaotai_delay_ms(2);
    assert(writing);
    /* One slot is being played. A ninth arrival must displace a waiter. */
    for (unsigned i=2;i<=9;++i) {
        memset(data,(int)i,sizeof data);
        assert(xiaotai_media_submit(44,&frame)==XIAOTAI_FRAME_OK);
    }
    hold_write=false;
    xt_stream_end(44);
    wait_phase(XT_STREAM_IDLE);
    puts("stream: live ingress keeps the newest audio while the sink holds a frame");
}

static void camera_loss(void)
{
    const xt_stream_config_t cfg={.generation=46,.volume=30,.camera=true,.four_three=true};
    expected_generation=46;
    camera_step=1;
    starve_forever=0;
    assert(!xt_stream_begin(&cfg));
    wait_phase(XT_STREAM_READY);
    xiaotai_media_frame_t f=take(true);
    assert(f.key && f.data[0]==1 && camera_step==2);
    camera_step=3;
    f=take(true);
    assert(f.key && f.data[0]==5 && requested_after_loss);
    xt_stream_end(46);
    wait_phase(XT_STREAM_IDLE);
    camera_step=0;
    puts("stream: a consumed camera error drops dependent pictures until a fresh key");
}

static void sender_pauses(void)
{
    const xt_stream_config_t cfg={.generation=47,.volume=40,.opus=true,.buffered=true};
    const uint8_t data[]={0xf8,0xff,0xfe};
    xiaotai_media_frame_t packet={.format=XIAOTAI_FRAME_OPUS_16K,.data=data,.size=sizeof data};
    assert(!xt_stream_begin(&cfg));
    wait_phase(XT_STREAM_READY);
    int before=writes;
    xt_stream_round_begin(47);
    /* The timeline wraps after this 20 ms packet. The next starts 60 ms
     * later. Arrival time must remain local for the playout gate. */
    packet.timestamp_ms=UINT32_MAX-19;
    assert(xiaotai_media_submit(47,&packet)==XIAOTAI_FRAME_OK);
    packet.timestamp_ms=60;
    assert(xiaotai_media_submit(47,&packet)==XIAOTAI_FRAME_OK);
    xt_stream_round_end(47);
    for (int i=0;i<500 && !xt_stream_drained(47);i++) xiaotai_delay_ms(4);
    assert(xt_stream_drained(47) && writes==before+5);
    xt_stream_round_begin(47);
    packet.timestamp_ms=9000;
    assert(xiaotai_media_submit(47,&packet)==XIAOTAI_FRAME_OK);
    xt_stream_round_end(47);
    for (int i=0;i<500 && !xt_stream_drained(47);i++) xiaotai_delay_ms(4);
    assert(xt_stream_drained(47) && writes==before+6);
    xt_stream_end(47);
    wait_phase(XT_STREAM_IDLE);
    puts("stream: sender pauses survive wrap and reset before a new round");
}

static void camera_ownership(void)
{
    const xiaotai_camera_t *a=xiaotai_hal_camera(0);
    const xiaotai_camera_mode_t mode={.width=960,.height=720,.fps=15,.format=XIAOTAI_CAMERA_H264};
    assert(a && !a->set_power(a->self,true) && !a->open(a->self,&mode));
    const xt_stream_config_t cfg={.generation=45,.volume=30,.camera=true,.four_three=true};
    starve_forever=0;
    assert(!xt_stream_begin(&cfg));
    wait_phase(XT_STREAM_FAILED);
    xt_stream_end(45);
    wait_phase(XT_STREAM_IDLE);
    xiaotai_camera_frame_t frame;
    assert(cameras==1 && !a->borrow(a->self,&frame));
    assert(!a->release(a->self,&frame) && !a->close(a->self));
    assert(!a->set_power(a->self,false) && cameras==0);
    puts("stream: failed acquisition leaves the incumbent camera running");
}

int main(void)
{
    assert(!xiaotai_hal_init());
    assert(!xt_stream_init());
    xt_stream_config_t cfg = {.generation=41,.volume=60,.camera=true,.send_audio=true,.four_three=true};
    atomic_store(&fail_open,1);
    assert(!xt_stream_begin(&cfg));
    wait_phase(XT_STREAM_FAILED);
    xt_stream_end(41);
    wait_phase(XT_STREAM_IDLE);
    atomic_store(&fail_open,0);
    assert(!xt_stream_begin(&cfg));
    wait_phase(XT_STREAM_READY);
    assert(xt_stream_begin(&cfg));
    expected_generation=41;
    assert(xiaotai_media_take(0,XIAOTAI_FRAME_AUDIO,consume)==XIAOTAI_FRAME_INVALID);
    assert(xiaotai_media_take(41,(xiaotai_frame_kind_t)99,consume)==XIAOTAI_FRAME_INVALID);
    assert(xiaotai_media_take(41,XIAOTAI_FRAME_AUDIO,NULL)==XIAOTAI_FRAME_INVALID);
    assert(xiaotai_media_take(40,XIAOTAI_FRAME_AUDIO,consume)==XIAOTAI_FRAME_INACTIVE);
    assert(xiaotai_media_take(0x100000029ULL,XIAOTAI_FRAME_AUDIO,consume)==XIAOTAI_FRAME_INACTIVE);
    assert(!received);
    xiaotai_media_frame_t a = take(false);
    assert(a.size==160 && a.format==XIAOTAI_FRAME_PCMA);
    const uint8_t dtx[]={0xf8,0xff,0xfe};
    assert(xiaotai_media_submit(41,&(xiaotai_media_frame_t){.format=XIAOTAI_FRAME_OPUS_16K,
        .data=dtx,.size=sizeof dtx})==XIAOTAI_FRAME_INVALID);
    assert(xiaotai_media_submit(40,&a)==XIAOTAI_FRAME_INACTIVE);
    assert(xiaotai_media_submit(41,&a)==XIAOTAI_FRAME_OK);
    assert(xiaotai_media_submit(41,NULL)==XIAOTAI_FRAME_INVALID);
    a.key=true;
    assert(xiaotai_media_submit(41,&a)==XIAOTAI_FRAME_INVALID);
    a.key=false;
    a.size=XIAOTAI_PCMA_DOWN_MAX+1;
    assert(xiaotai_media_submit(41,&a)==XIAOTAI_FRAME_INVALID);
    next_result=XIAOTAI_FRAME_AGAIN;
    xiaotai_media_frame_t v = take(true);
    assert(v.key && v.size==32 && v.data[0]==0x59);
    next_result=XIAOTAI_FRAME_OK;
    v=take(true);
    assert(v.key && v.size==32 && v.data[0]==0x59);
    assert(xt_stream_privacy(40,true,true)<0);
    assert(!xt_stream_privacy(41,true,true));
    v = take(true);
    assert(v.key && v.size==sizeof(black_720x960) && !memcmp(v.data,black_720x960,v.size));
    a = take(false);
    for (size_t i=0;i<a.size;i++) assert(a.data[i]==0xd5);
    /* A successful reopen after privacy may still produce zero frames.
     * Keep the original take deadline: recover locally, without a new call. */
    assert(!cameras);
    int stalled=camera_starts+1;
    starve_at=stalled;
    assert(!xt_stream_privacy(41,false,false));
    v = take(true);
    assert(v.key && v.data[0]==0x59);
    assert(camera_starts==stalled+1 && cameras==1 && xt_stream_phase()==XT_STREAM_READY);
    assert(take(false).format==XIAOTAI_FRAME_PCMA);
    puts("stream: recovered a silent camera on privacy exit, next frame is an IDR");
    assert(atomic_load(&writes)>0);
    xt_stream_publish(41,true,false);
    for (int i=0;i<500 && !xt_stream_camera_idle(41);i++) xiaotai_delay_ms(2);
    assert(xt_stream_camera_idle(41) && !cameras && !xt_stream_camera_idle(42));
    xt_stream_publish(41,true,true);
    v=take(true);
    assert(v.key && v.data[0]==0x59 && cameras==1 && !xt_stream_camera_idle(41));
    /* A published loan blocked by a slow consumer is not a silent source. */
    int before_pause=camera_starts;
    xiaotai_delay_ms(750);
    v=take(true);
    assert(v.key && camera_starts==before_pause && cameras==1);

    /* Drop the source after a successful frame. Stop sending while the
     * recovery close is blocked. No stale reopen or privacy bypass. */
    starve_at=camera_starts;
    hold_close=1;
    for (int i=0;i<600 && !closing_camera;i++) xiaotai_delay_ms(4);
    assert(closing_camera && cameras==1);
    xt_stream_publish(41,true,false);
    assert(!xt_stream_camera_idle(41));
    hold_close=0;
    for (int i=0;i<500 && !xt_stream_camera_idle(41);i++) xiaotai_delay_ms(2);
    assert(xt_stream_camera_idle(41) && !cameras && camera_starts==before_pause);
    assert(xt_stream_phase()==XT_STREAM_READY);
    puts("stream: slow consumer keeps camera, revoked send during recovery stays closed");
    xt_stream_end(40);
    assert(xt_stream_phase()==XT_STREAM_READY);
    xt_stream_end(41);
    wait_phase(XT_STREAM_IDLE);
    assert(!atomic_load(&cameras));
    cfg = (xt_stream_config_t){.generation=42,.volume=40,.opus=true,.buffered=true};
    hold_open=true;
    assert(!xt_stream_begin(&cfg));
    assert(xt_stream_phase()==XT_STREAM_STARTING);
    const uint8_t packet[]={0xf8,0xff,0xfe};
    xiaotai_media_frame_t first={.format=XIAOTAI_FRAME_OPUS_16K,.data=packet,.size=sizeof(packet)};
    assert(xiaotai_media_submit(41,&first)==XIAOTAI_FRAME_INACTIVE);
    assert(xiaotai_media_submit(42,&first)==XIAOTAI_FRAME_AGAIN);
    assert(xiaotai_media_take(42,XIAOTAI_FRAME_AUDIO,consume)==XIAOTAI_FRAME_INACTIVE);
    hold_open=false;
    wait_phase(XT_STREAM_READY);
    xiaotai_delay_ms(60);
    assert(xiaotai_media_submit(42,&(xiaotai_media_frame_t){.format=XIAOTAI_FRAME_PCMA,
        .data=dtx,.size=sizeof dtx})==XIAOTAI_FRAME_INVALID);
    expected_generation=42;
    assert(xiaotai_media_take(42,XIAOTAI_FRAME_AUDIO,consume)==XIAOTAI_FRAME_AGAIN);
    xt_stream_publish(42,true,false);
    a = take(false);
    assert(a.format==XIAOTAI_FRAME_OPUS_16K && a.size>0);
    int before_mute=atomic_load(&flushes);
    xt_stream_volume(0);
    for (int i=0;i<400 && (flushes==before_mute || sink_level);i++) xiaotai_delay_ms(3);
    assert(!sink_level && flushes>before_mute);
    int before=atomic_load(&writes);
    assert(xiaotai_media_submit(41,&a)==XIAOTAI_FRAME_INACTIVE);
    assert(xiaotai_media_submit(42,&a)==XIAOTAI_FRAME_OK);
    xt_stream_round_end(42);
    for (int i=0;i<500 && atomic_load(&writes)==before;i++) xiaotai_delay_ms(4);
    assert(atomic_load(&writes)>before && atomic_load(&sink_peak)==0);
    xt_stream_volume(36);
    for (int i=0;i<400 && sink_level!=36;i++) xiaotai_delay_ms(3);
    assert(sink_level==36);
    a=take(false);
    before=atomic_load(&writes);
    assert(xiaotai_media_submit(42,&a)==XIAOTAI_FRAME_OK);
    xt_stream_round_end(42);
    for (int i=0;i<500 && atomic_load(&writes)==before;i++) xiaotai_delay_ms(4);
    assert(atomic_load(&writes)>before && atomic_load(&sink_peak)>0);
    puts("stream: active Opus mute flushes queued playout, writes silence and resumes on next gain");
    /* A 40 ms Opus packet containing two 20 ms DTX frames. The device
     * consumes one period per write, including the first period. */
    const uint8_t two[]={0xf9,0xff,0xfe,0xff,0xfe};
    first.data=two;
    first.size=sizeof(two);
    before=writes;
    xt_stream_round_begin(42);
    assert(xiaotai_media_submit(42,&first)==XIAOTAI_FRAME_OK);
    xt_stream_round_end(42);
    for (int i=0;i<500 && writes<before+2;i++) xiaotai_delay_ms(4);
    assert(writes==before+2);
    puts("stream: long AI packet reaches the speaker in two periods");
    xt_stream_interrupt(42);
    /* The owner can still have an old packet on its stack at interruption. */
    assert(xiaotai_media_submit(42,&first)==XIAOTAI_FRAME_AGAIN);
    for (int i=0; i<500 && !xt_stream_drained(42); ++i) xiaotai_delay_ms(4);
    assert(xt_stream_drained(42));
    xt_stream_round_begin(42);
    assert(xiaotai_media_submit(42,&first)==XIAOTAI_FRAME_OK);
    xt_stream_round_end(42);
    for (int i=0;i<500 && writes<before+4;i++) xiaotai_delay_ms(4);
    assert(writes==before+4);
    /* Six 20 ms DTX frames are one legal 120 ms downlink packet. */
    const uint8_t six[]={0xfb,6,0xff,0xfe,0xff,0xfe,0xff,0xfe,0xff,0xfe,0xff,0xfe,0xff,0xfe};
    first.data=six;
    first.size=sizeof six;
    before=writes;
    xt_stream_round_begin(42);
    assert(xiaotai_media_submit(42,&first)==XIAOTAI_FRAME_OK);
    xt_stream_round_end(42);
    for (int i=0;i<500 && writes<before+6;i++) xiaotai_delay_ms(4);
    assert(writes==before+6);
    const uint8_t seven[]={0xfb,7,0xff,0xfe,0xff,0xfe,0xff,0xfe,0xff,0xfe,0xff,0xfe,0xff,0xfe,0xff,0xfe};
    first.data=seven;
    first.size=sizeof seven;
    assert(xiaotai_media_submit(42,&first)==XIAOTAI_FRAME_INVALID);
    xt_stream_end(42);
    wait_phase(XT_STREAM_IDLE);
    assert(xiaotai_media_submit(42,&a)==XIAOTAI_FRAME_INACTIVE);
    assert(xiaotai_media_take(42,XIAOTAI_FRAME_AUDIO,consume)==XIAOTAI_FRAME_INACTIVE);
    assert(atomic_load(&opens)==2 && atomic_load(&closes)==2);
    /* A permanently silent source gets one attempt, then the original
     * stream deadline. Do not prolong the session with repeated reopen. */
    int prior=camera_starts;
    starve_forever=1;
    cfg=(xt_stream_config_t){.generation=43,.volume=40,.camera=true,.send_audio=true,.four_three=true};
    assert(!xt_stream_begin(&cfg));
    wait_phase(XT_STREAM_READY);
    for (int i=0;i<500 && xt_stream_phase()==XT_STREAM_READY;i++) xiaotai_delay_ms(10);
    wait_phase(XT_STREAM_FAILED);
    assert(xt_stream_error()==-ETIMEDOUT && camera_starts==prior+2 && !cameras);
    xt_stream_end(43);
    wait_phase(XT_STREAM_IDLE);
    puts("stream: persistent starvation times out after one local reopen");
    assert(atomic_load(&opens)==3 && atomic_load(&closes)==3);
    realtime_pressure();
    camera_ownership();
    camera_loss();
    /* The last PCM close failed after hardware teardown. Its diagnostic
     * lasts through IDLE, and the next generation must still reach READY. */
    for (unsigned i = 0; i < 2; ++i) {
        cfg = (xt_stream_config_t){.generation = 400 + i, .volume = 40, .send_audio = true};
        assert(!xt_stream_begin(&cfg));
        wait_phase(XT_STREAM_READY);
        assert(!xt_stream_error());
        if (!i) atomic_store(&restore_error, -EAGAIN);
        xt_stream_end(cfg.generation);
        wait_phase(XT_STREAM_IDLE);
        assert(xt_stream_error() == (i ? 0 : -ETIMEDOUT));
    }
    puts("stream: failed OEM restore reported and next generation opened");
    sender_pauses();
    xt_stream_shutdown();
    assert(opens==closes);
    puts("stream: async start failure, PCMA, Opus, key frames, privacy, drain and teardown passed");
    return 0;
}
