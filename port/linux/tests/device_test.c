// SPDX-License-Identifier: MIT
#include "xt_linux.h"
#include "../rv1106/output_pcm.h"
#include "../rv1106/annexb.h"
#include "../rv1106/peripherals.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>

#include <errno.h>
#include <inttypes.h>
#include <string.h>
#include <time.h>

static void check_recovery_picture(void)
{
    const uint8_t key[]={0,0,0,1,0x67,0x42,0,0,3,1,0x80, 0,0,1,0x68,0x81, 0,0,1,0x65,0x88};
    const uint8_t delta[]={0,0,1,0x41,0x80};
    const uint8_t no_pps[]={0,0,1,0x67,0x81, 0,0,0,1,0x65,0x88};
    assert(xt_avc_picture(key,sizeof key)==1);
    assert(xt_avc_picture(delta,sizeof delta)==0);
    assert(xt_avc_picture(key+11,sizeof key-11)<0);
    assert(xt_avc_picture(key+16,sizeof key-16)<0);
    assert(xt_avc_picture(key,sizeof key-1)<0);
    assert(xt_avc_picture(no_pps,sizeof no_pps)<0);
    assert(xt_avc_picture(delta,0)<0);
}

static void check_master_volume(void)
{
    const int16_t mono[]={INT16_MIN,-10000,-1,0,1,10000,INT16_MAX};
    int16_t stereo[14];
    int previous=-1;
    for (int level=0;level<=100;level++) {
        xt_output_stereo(stereo,mono,7,level);
        assert(stereo[12]>previous);
        previous=stereo[12];
        for (int i=0;i<7;i++) {
            /* The speaker curve must stay bit-exact at every volume. */
            assert(stereo[2*i]==(int32_t)mono[i]*level*level/10000);
            if (level<25)
                assert(stereo[2*i+1]==(int32_t)mono[i]*level*level/625);
            else
                assert(stereo[2*i+1]==mono[i]);
            if (!level) assert(!stereo[2*i] && !stereo[2*i+1]);
        }
        assert(stereo[6]==0 && stereo[2]==-stereo[10]);
        if (level==19) assert(stereo[10]==361 && stereo[11]==5776);
        if (level==50) assert(stereo[2]==-2500 && stereo[12]==8191);
    }
    xt_output_stereo(stereo,mono,7,101);
    for (int i=0;i<14;i++) assert(!stereo[i]);
    xt_output_stereo(stereo,mono,7,-1);
    for (int i=0;i<14;i++) assert(!stereo[i]);
    puts("device: 101 output levels, exact mute, monotonic peaks and bounded echo reference passed");
}

static int64_t ms(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC,&t)) return -1;
    return (int64_t)t.tv_sec*1000+t.tv_nsec/1000000;
}

/* Caller owns the audio lease for the entire series. Require both fresh
 * audio and a new IDR after every restart. Never write frames to disk. */
static int sample(const xt_av_ops_t *av,int mode,unsigned index)
{
    static uint8_t image[2*1024*1024];
    int16_t pcm[320];
    int64_t start=ms();
    if (start<0) return -EIO;
    int audio=0, video=0, raw=mode<0;
    int rc=raw?0:av->video_open(mode);
    if (rc) return rc;
    int64_t elapsed=0;
    do {
        xt_audio_meta_t a={0};
        rc=av->read(pcm,320,&a,0,40);
        if (rc && rc!=-EAGAIN) break;
        if (!rc && a.samples) ++audio;
        if (raw) {
            rc=av->nv12(image);
            if (!rc) ++video;
        } else {
            xt_video_meta_t v={0};
            rc=av->video(image,sizeof image,&v,!video,40);
            if (!rc && v.size && (v.key || video)) ++video;
        }
        if (rc && rc!=-EAGAIN) break;
        elapsed=ms()-start;
        if (elapsed<0 || elapsed>2200) { rc=-ETIMEDOUT; break; }
        if (video>=3 && audio>=3) { rc=0; break; }
    } while (1);
    if (raw) av->nv12_close();
    else av->video_close();
    printf("HIL restart round=%u mode=%d pcm=%d frames=%d active_ms=%" PRId64 " rc=%d\n",
           index,mode,audio,video,elapsed,rc);
    return rc;
}

static int restart(const xt_av_ops_t *av)
{
    if (!av->open || !av->close || !av->read || !av->video_open || !av->video ||
        !av->video_close || !av->nv12 || !av->nv12_close) return -ENODEV;
    int rc=av->open();
    if (rc) return rc;
    const int modes[]={0,0,1,1,-1,-1,0};
    for (unsigned i=0;!rc && i<sizeof modes/sizeof modes[0];++i)
        rc=sample(av,modes[i],i+1);
    int closed=av->close();
    return rc?rc:closed;
}

static int opens, closes, leases, fail_at;
static int begin(void) { ++leases; return 0; }
static int end(void) { --leases; return 0; }
static int enter(int mode) { (void)mode; ++opens; return 0; }
static void leave(void) { ++closes; }
static int mic(int16_t *buf,size_t cap,xt_audio_meta_t *a,int detect, int timeout_ms)
{
    assert(timeout_ms >= 0 && timeout_ms <= 40);
    (void)buf; (void)cap; (void)detect;
    a->samples=320;
    return 0;
}
static int coded(uint8_t *buf,size_t cap,xt_video_meta_t *v,int key, int timeout_ms)
{
    assert(timeout_ms >= 0 && timeout_ms <= 40);
    (void)buf; (void)cap;
    if (opens==fail_at) return -EIO;
    v->key=key; v->size=1;
    return 0;
}
static int raw(uint8_t *buf)
{
    (void)buf;
    if (opens==closes) ++opens;
    return opens==fail_at?-EIO:0;
}

static int sink(const int16_t *buf,unsigned n,int boost,int ms)
{
    (void)buf; (void)n; (void)boost; (void)ms;
    return 0;
}
static void check_table(void)
{
    const xt_device_ops_t complete={
        .av={.recover=begin,.open=begin,.open_unprocessed=begin,.close=end,.volume=enter,.get_volume=begin,
             .read=mic,.write=sink,.flush=end,.video_portrait=begin,.video_open=enter,
             .video=coded,.video_close=leave,.nv12=raw,.nv12_close=leave},
        .begin=xt_port_scaler_open,.fit=xt_port_scaler_fit,.end=xt_port_scaler_close};
    assert(xt_device_complete(&complete) && !xt_device_complete(NULL));
#define MISSING(field) do { xt_device_ops_t copy=complete; copy.field=NULL; assert(!xt_device_complete(&copy)); } while (0)
    MISSING(av.open); MISSING(av.open_unprocessed); MISSING(av.close); MISSING(av.recover); MISSING(av.get_volume);
    MISSING(av.volume); MISSING(av.read); MISSING(av.write); MISSING(av.flush);
    MISSING(av.video_portrait); MISSING(av.video_open); MISSING(av.video); MISSING(av.video_close);
    MISSING(av.nv12); MISSING(av.nv12_close); MISSING(begin); MISSING(fit); MISSING(end);
#undef MISSING
    puts("device: complete and 18 partial peripheral tables checked");
}

int main(int argc,char **argv)
{
    const xt_av_ops_t *idle=xt_port_av();
    assert(idle && idle->read && idle->write && idle->video && idle->video_portrait);
    assert(idle->read(NULL,0,NULL,0,0) == -ENODEV);
    assert(idle->write(NULL,0,0,0) == -ENODEV);
    assert(idle->video(NULL,0,NULL,0,0) == -ENODEV && idle->video_portrait() == -ENODEV);
    if (argc!=1) {
        if (argc!=2 || strcmp(argv[1],"--camera-restart")) return 64;
        setvbuf(stdout,NULL,_IOLBF,0);
        if (xt_linux_attach()) return 77;
        int rc=restart(xt_port_av());
        printf("HIL camera restart rc=%d\n",rc);
        return rc?1:0;
    }
    check_table();
    check_master_volume();
    check_recovery_picture();
    const xt_av_ops_t fake={.open=begin,.close=end,.read=mic,
        .video_open=enter,.video=coded,.video_close=leave,.nv12=raw,.nv12_close=leave};
    for (fail_at=0;fail_at<=7;++fail_at) {
        opens=closes=0;
        assert(restart(&fake)==(fail_at?-EIO:0));
        assert(opens==(fail_at?fail_at:7) && opens==closes && !leases);
    }
    /* Stock Ultra DTS and Ultra fastboot DTS publish different SoC IDs. */
    const char stock[]="rockchip,rv1103g-38x38-ipc-v10\0rockchip,rv1106g3";
    const char fast[]="rockchip,rv1106g-evb1-v11\0rockchip,rv1106";
    const char other[]="rockchip,rk3588";
    const char partial[]="rockchip,rv1106-bad";
    const char embedded[]="prefixrockchip,rv1106";
    assert(xt_linux_compatible(stock,sizeof(stock)));
    assert(xt_linux_compatible(fast,sizeof(fast)));
    assert(!xt_linux_compatible(stock,sizeof(stock)-1));
    assert(!xt_linux_compatible(fast,sizeof(fast)-1));
    assert(!xt_linux_compatible(other,sizeof(other)));
    assert(!xt_linux_compatible(partial,sizeof(partial)));
    assert(!xt_linux_compatible(embedded,sizeof(embedded)));
    assert(!xt_linux_compatible(NULL,0));
    puts("device: both SDK device trees accepted, wrong chip and malformed properties rejected");
    return 0;
}
