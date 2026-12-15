#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "rv1106_media.h"
#include "xiaotai_audio_buffer.h"
#include "xiaotai_media_policy.h"
#include "vision_camera.h"
#include "media_black_h264.h"
#ifdef APP_WITH_UI
#include "app_video.h"
#endif
#include <tirtc/tiRTC.h>
#include <opus/opus.h>
#include <rk_mpi_sys.h>
#include <rk_mpi_ai.h>
#include <rk_mpi_ao.h>
#include <rk_mpi_amix.h>
#include <rk_mpi_mb.h>
#include <rk_mpi_vi.h>
#include <rk_mpi_venc.h>
#include <rk_aiq_user_api2_sysctl.h>
#include <rk_aiq_user_api2_ae.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define RATE 16000
#define SAMPLES 320
#define QUEUE_COUNT XIAOTAI_AI_PACKET_CAPACITY
#define QUEUE_SAMPLES_MAX 10240u /* At most 640ms at 16kHz, regardless of codec packet size. */
#define AUDIO_MAX_AGE_MS 250
#define VIDEO_MAX_AGE_MS 500
#define RESYNC_DEADLINE_MS 1000
#define RESYNC_FRAME_MAX 16384u
#define RESYNC_BYTES_MAX (16u * 1024u * 1024u)
#define PAYLOAD_MAX 4096
#define VIDEO_MAX (2u * 1024u * 1024u)
#define RESTORE_DIRECTORY "/run/luckfox-tirtc-media"
#define RESTORE_MARKER RESTORE_DIRECTORY "/restore-rkipc"
#define RKIPC_EXECUTABLE "/oem/usr/bin/rkipc"
#define RKIPC_IQ "/oem/usr/share/iqfiles"
#define CHECK_RK(call) do { int r_ = (call); if (r_) { \
    fprintf(stderr, "media: %s failed 0x%x\n", #call, r_); return -EIO; } } while (0)

typedef struct {
    unsigned char data[PAYLOAD_MAX];
    size_t length;
    unsigned media, flags;
    uint64_t epoch;
    unsigned samples;
    uint32_t timestamp_ms, received_ms;
    DeviceBusiness business;
    uint64_t generation;
    unsigned prompt_token;
} AudioItem;

typedef struct {
    int old[2], captured;
    unsigned pending; /* Controls possibly changed since the pre-AO snapshot. */
} AudioOutputRoute;

typedef struct {
    pthread_mutex_t lock, queue_lock, play_lock, clock_lock;
    pthread_cond_t queue_ready, transition_done;
    atomic_uint business;
    atomic_int running, playback_error;
    atomic_int ai_output_ready; /* AI prefix may commit only after graph/prime. */
    /* Native ARM32 token. The high bit means cancelled; only the playback
     * worker may clear that state after flushing AO under play_lock. */
    atomic_uint prompt_token;
    atomic_uint prompt_inflight;
    unsigned prompt_serial; /* g.lock; never reused during process lifetime. */
    int lock_fd, sys, ai_dev, ai_chn, vqe, ao_dev, ao_chn, transitioning;
    atomic_int aed_enabled;
    int vi_dev, vi_chn, vision_chn, vision_sys, vision_lock_owned, venc, receiving, bound, worker_started;
    int loopback_saved, rkipc_stopped, rkipc_pid;
    AudioOutputRoute output_route; /* g.lock; one snapshot per physical AO lifetime. */
    char old_loopback[128], rkipc_args[2048], rkipc_exe[512];
    char *rkipc_argv[32];
    rk_aiq_sys_ctx_t *isp;
    int isp_started;
    pthread_t worker;
    OpusDecoder *decoder;
    AudioItem queue[QUEUE_COUNT];
    unsigned head, count;
    uint64_t epoch, generation;
    uint64_t resource_serial;
    uint64_t playback_prepared_resource, playback_prepared_generation; /* g.lock */
    /* g.lock; live Sources opened under this STREAM lease, including
     * downlink-only Sources which never perform a first capture read. */
    uint64_t stream_source_generation;
    unsigned stream_sources;
    unsigned queued_samples;
    xiaotai_audio_buffer_t ai_buffer; /* queue_lock */
    uint32_t ai_tail_ms;
    int ai_round_ended;
    Rv1106PlaybackClock playback_clock; /* clock_lock; lifecycle also holds lock. */
    int64_t clock_sample_ms; /* clock_lock; no hardware wait in readers. */
} Media;

typedef struct {
    int codec, video, output_rate;
    DeviceBusiness business;
    OpusEncoder *encoder;
    int16_t pcm[SAMPLES];
    int16_t decimate_history[63];
    unsigned decimate_at, decimate_phase;
    /* AI frames can span packet boundaries; preserve all samples. */
    int16_t pending[4096];
    size_t pending_at, pending_count;
    unsigned char audio[PAYLOAD_MAX];
    unsigned char *video_data;
    uint64_t resource_serial, open_lease_serial, pending_pts;
    uint64_t audio_cursor, media_generation, privacy_epoch, video_privacy_epoch;
    uint64_t audio_privacy_epoch, audio_pts_ns;
    int audio_muted;
} Source;

static Media g = {
    .lock = PTHREAD_MUTEX_INITIALIZER,
    .queue_lock = PTHREAD_MUTEX_INITIALIZER,
    .play_lock = PTHREAD_MUTEX_INITIALIZER,
    .clock_lock = PTHREAD_MUTEX_INITIALIZER,
    .queue_ready = PTHREAD_COND_INITIALIZER,
    .transition_done = PTHREAD_COND_INITIALIZER,
    .lock_fd = -1
};

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
static uint64_t now_ns(void) {
    struct timespec ts;clock_gettime(CLOCK_MONOTONIC,&ts);
    return (uint64_t)ts.tv_sec*UINT64_C(1000000000)+(uint64_t)ts.tv_nsec;
}

/* The acquisition worker never takes g.lock. Lock order: g.lock may enter
 * hub.lock/queue_lock/play_lock; none of those enter g.lock. Observers run with
 * only observer_lock held and must bounded-copy into their own queue. */
#define PCM_RING_COUNT 64u
typedef struct { uint64_t sequence,pts_ns; int16_t pcm[SAMPLES]; } PcmSlot;
typedef struct {
    pthread_mutex_t lock,observer_lock;
    pthread_cond_t ready;
    pthread_t thread;
    atomic_int running,enabled,playback_block,microphone_muted;
    atomic_uint playback_started;
    int started;
    PcmSlot ring[PCM_RING_COUNT];
    uint64_t sequence;
    int64_t warm_until_ms;
    Rv1106ListenSnapshot snapshot;
    Rv1106PcmObserver observer;
    void *observer_context;
} AudioHub;
static AudioHub hub={.lock=PTHREAD_MUTEX_INITIALIZER,.observer_lock=PTHREAD_MUTEX_INITIALIZER,
    .ready=PTHREAD_COND_INITIALIZER};
static Rv1106ListenState hub_policy(int64_t now);
static void hub_update_state(Rv1106ListenState state,int error);
static pthread_once_t hub_once=PTHREAD_ONCE_INIT;
static void hub_initialize(void) {
    pthread_condattr_t attr;pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr,CLOCK_MONOTONIC);
    pthread_cond_destroy(&hub.ready);pthread_cond_init(&hub.ready,&attr);
    pthread_cond_destroy(&g.queue_ready);pthread_cond_init(&g.queue_ready,&attr);
    pthread_condattr_destroy(&attr);
}
static struct {
    pthread_mutex_t lock;
    unsigned business,flags;
    uint64_t generation,epoch,camera_epoch,audio_epoch,audio_resume_ns;
    uint64_t camera_resume_ns;
} privacy={.lock=PTHREAD_MUTEX_INITIALIZER};
static void privacy_reset(unsigned business,uint64_t generation) {
    pthread_mutex_lock(&privacy.lock);privacy.business=business;
    privacy.generation=generation;privacy.flags=0;++privacy.epoch;++privacy.camera_epoch;
    ++privacy.audio_epoch;privacy.audio_resume_ns=now_ns();
    privacy.camera_resume_ns=now_ns();
    atomic_store(&hub.microphone_muted,0);pthread_mutex_unlock(&privacy.lock);
}
int rv1106_media_set_mute(unsigned business,uint64_t generation,unsigned mask,int muted) {
    if(!mask || mask&~(RV1106_MUTE_MICROPHONE|RV1106_MUTE_CAMERA) || (muted!=0&&muted!=1))return -EINVAL;
    pthread_mutex_lock(&privacy.lock);
    int rc=0;
    if(!business || !generation || privacy.business!=business || privacy.generation!=generation)rc=-ESTALE;
    else {
        unsigned previous=privacy.flags;
        if(muted)privacy.flags|=mask;else privacy.flags&=~mask;
        if(previous!=privacy.flags)++privacy.epoch;
        if((previous^privacy.flags)&RV1106_MUTE_CAMERA){++privacy.camera_epoch;privacy.camera_resume_ns=now_ns();}
        if((previous^privacy.flags)&RV1106_MUTE_MICROPHONE) {
            ++privacy.audio_epoch;
            if(!(privacy.flags&RV1106_MUTE_MICROPHONE))privacy.audio_resume_ns=now_ns();
        }
        atomic_store(&hub.microphone_muted,!!(privacy.flags&RV1106_MUTE_MICROPHONE));
    }
    pthread_mutex_unlock(&privacy.lock);
    if(!rc && (mask&RV1106_MUTE_MICROPHONE))hub_update_state(hub_policy(now_ms()),0);
    return rc;
}
int rv1106_media_mute_snapshot(Rv1106MuteSnapshot *out) {
    if(!out)return -EINVAL;
    /* A diagnostic read must not wait behind an SDK send holding the privacy
     * barrier. The caller retains its last confirmed value while busy. */
    if(pthread_mutex_trylock(&privacy.lock))return -EAGAIN;
    *out=(Rv1106MuteSnapshot){privacy.business,privacy.generation,
        !!(privacy.flags&RV1106_MUTE_MICROPHONE),!!(privacy.flags&RV1106_MUTE_CAMERA)};
    pthread_mutex_unlock(&privacy.lock);return 0;
}
static void stop_hardware(void);

static void hub_notify(const Rv1106PcmFrame *frame) {
    pthread_mutex_lock(&hub.observer_lock);
    pthread_mutex_lock(&hub.lock);
    int current=frame->capture_epoch==hub.snapshot.capture_epoch;
    pthread_mutex_unlock(&hub.lock);
    if(current && atomic_load(&hub.enabled) && hub.observer &&
       (!frame->sample_count || hub_policy(now_ms())==RV1106_LISTEN_READY))
        hub.observer(hub.observer_context,frame);
    pthread_mutex_unlock(&hub.observer_lock);
}
static Rv1106ListenState hub_policy(int64_t now) {
    if(!atomic_load(&hub.enabled))return RV1106_LISTEN_OFF;
    if(atomic_load(&hub.microphone_muted))return RV1106_LISTEN_MUTED;
    if(atomic_load(&g.business)>DEVICE_BUSINESS_STREAM)return RV1106_LISTEN_BUSINESS;
    if(atomic_load(&hub.playback_block))return RV1106_LISTEN_PLAYBACK;
    pthread_mutex_lock(&hub.lock);int warming=now<hub.warm_until_ms;pthread_mutex_unlock(&hub.lock);
    return warming?RV1106_LISTEN_WARMUP:RV1106_LISTEN_READY;
}
static void hub_update_state(Rv1106ListenState state,int error) {
    Rv1106PcmFrame notice={0};int changed;
    pthread_mutex_lock(&hub.lock);
    changed=hub.snapshot.state!=state || hub.snapshot.error!=error;
    if(changed) {
        if(hub.snapshot.state==RV1106_LISTEN_OFF || hub.snapshot.state==RV1106_LISTEN_BUSINESS || hub.snapshot.state==RV1106_LISTEN_PLAYBACK ||
           hub.snapshot.state==RV1106_LISTEN_MUTED || hub.snapshot.state==RV1106_LISTEN_ERROR) {
            if(state==RV1106_LISTEN_READY){hub.warm_until_ms=now_ms()+3000;state=RV1106_LISTEN_WARMUP;}
        }
        hub.snapshot.state=state;hub.snapshot.error=error;++hub.snapshot.capture_epoch;
        notice.capture_epoch=hub.snapshot.capture_epoch;notice.state=state;notice.aed_error=error;
        notice.monotonic_ns=(uint64_t)now_ms()*UINT64_C(1000000);
    }
    hub.snapshot.enabled=atomic_load(&hub.enabled);
    hub.snapshot.audio_running=atomic_load(&hub.running);
    hub.snapshot.aed_ready=atomic_load(&g.aed_enabled);
    hub.snapshot.automatic_supported=atomic_load(&g.aed_enabled);
    /* New PCM and shutdown wake readers separately. An unchanged status
     * provides no work for a reader waiting for the next sequence. */
    if(changed)pthread_cond_broadcast(&hub.ready);
    pthread_mutex_unlock(&hub.lock);
    if(changed)hub_notify(&notice);
}
/* Called with the lifecycle lock. Keep a short business pulse even if the
 * capture worker is inside GetFrame. Notify only after releasing g.lock. */
static void hub_business_boundary(int entered,Rv1106PcmFrame *notice) {
    pthread_mutex_lock(&hub.lock);
    if(!entered)hub.warm_until_ms=now_ms()+3000;
    hub.snapshot.state=atomic_load(&hub.enabled)?
        (entered?RV1106_LISTEN_BUSINESS:RV1106_LISTEN_WARMUP):RV1106_LISTEN_OFF;
    hub.snapshot.error=0;++hub.snapshot.capture_epoch;
    *notice=(Rv1106PcmFrame){.capture_epoch=hub.snapshot.capture_epoch,
        .state=hub.snapshot.state,.monotonic_ns=now_ns()};
    pthread_cond_broadcast(&hub.ready);pthread_mutex_unlock(&hub.lock);
}
static void *capture_worker(void *unused) {
    (void)unused;
    Rv1106PcmFrame assembled={0};unsigned count=0;
    uint64_t expected_pts=0,first_pts=0;int64_t last_frame=now_ms();
    int event=0,loud=0,ae=0;float db=0;
    unsigned observed_playback=atomic_load(&hub.playback_started);
    while(atomic_load(&hub.running)) {
        unsigned playback=atomic_load(&hub.playback_started);
        if(playback!=observed_playback) {
            observed_playback=playback;
            /* Remember even a brief enqueue/drain pulse missed between reads;
             * never publish capture backlog as a new clean preroll. */
            hub_update_state(RV1106_LISTEN_PLAYBACK,0);
        }
        if(now_ms()-last_frame<250)hub_update_state(hub_policy(now_ms()),0);
        AUDIO_FRAME_S frame={0};int rc=RK_MPI_AI_GetFrame(0,0,&frame,NULL,100);
        if(rc) {
            if(now_ms()-last_frame>=250){count=0;expected_pts=0;hub_update_state(RV1106_LISTEN_ERROR,-ETIMEDOUT);}
            continue;
        }
        void *data=RK_MPI_MB_Handle2VirAddr(frame.pMbBlk);
        unsigned n=frame.u32Len/2;
        if(!data || !n || (frame.u32Len&1) || n>4096 || frame.enBitWidth!=AUDIO_BIT_WIDTH_16 || frame.enSoundMode!=AUDIO_SOUND_MODE_MONO) {
            RK_MPI_AI_ReleaseFrame(0,0,&frame,NULL);count=0;expected_pts=0;
            hub_update_state(RV1106_LISTEN_ERROR,-EPROTO);continue;
        }
        int64_t age=now_ms()-(int64_t)(frame.u64TimeStamp/1000);
        uint64_t pts=frame.u64TimeStamp;
        if(age>AUDIO_MAX_AGE_MS || age < -50) {
            RK_MPI_AI_ReleaseFrame(0,0,&frame,NULL);count=0;expected_pts=0;
            pthread_mutex_lock(&hub.lock);++hub.snapshot.discontinuities;pthread_mutex_unlock(&hub.lock);
            hub_update_state(RV1106_LISTEN_ERROR,-ESTALE);continue;
        }
        if(expected_pts && (pts>expected_pts+1000 || pts+1000<expected_pts)) {
            count=0;pthread_mutex_lock(&hub.lock);++hub.snapshot.discontinuities;pthread_mutex_unlock(&hub.lock);
            hub_update_state(RV1106_LISTEN_ERROR,-EPIPE);
        }
        expected_pts=pts+(uint64_t)n*1000000u/RATE;last_frame=now_ms();
        hub_update_state(hub_policy(last_frame),0);
        unsigned business=atomic_load(&g.business);
        /* Call capture still feeds AEC and the PCM ring. The sound monitor is
         * suspended by the lease, so bypass its per-frame DSP result query. */
        int monitor_paused=business==DEVICE_BUSINESS_VOIP || business==DEVICE_BUSINESS_CALL;
        AI_AED_RESULT_S a={0};
        int ar=monitor_paused?-ECANCELED:
            atomic_load(&g.aed_enabled)?RK_MPI_AI_GetAedResult(0,0,&a):-ENOTSUP;
        if(!ar) {
            if(!isfinite(a.lsdResult) || (a.bAcousticEventDetected!=0&&a.bAcousticEventDetected!=1) ||
               (a.bLoudSoundDetected!=0&&a.bLoudSoundDetected!=1))ar=-EPROTO;
        }
        const int16_t *samples=data;unsigned at=0;
        while(at<n && atomic_load(&hub.running)) {
            if(!count){first_pts=pts+(uint64_t)at*1000000u/RATE;event=loud=ae=0;}
            unsigned take=n-at;if(take>SAMPLES-count)take=SAMPLES-count;
            memcpy(assembled.pcm+count,samples+at,take*2);count+=take;at+=take;
            if(ar)ae=ar;else{event|=!!a.bAcousticEventDetected;loud|=!!a.bLoudSoundDetected;db=a.lsdResult;}
            if(count==SAMPLES) {
                assembled.rms_dbfs=-120.0f;
                if(!monitor_paused) {
                    double energy=0;
                    for(unsigned i=0;i<SAMPLES;++i)energy+=(double)assembled.pcm[i]*assembled.pcm[i];
                    if(energy)assembled.rms_dbfs=20.0*log10(sqrt(energy/SAMPLES)/32768.0);
                }
                assembled.sample_count=SAMPLES;assembled.monotonic_ns=first_pts*1000;
                assembled.aed_event=event;assembled.aed_loud=loud;assembled.aed_error=ae;assembled.aed_db=db;
                if(!ae && (event||loud) && assembled.rms_dbfs<-60.0f)
                    assembled.aed_error=ae=-ESTALE;
                /* A latched positive cannot extend digital silence forever;
                 * a negative detector with strong PCM is not confirmed quiet.
                 * Constant values alone are valid for stable real windows:
                 * AED has no public result sequence or timestamp. */
                if(!ae && !(event||loud) && assembled.rms_dbfs>-40.0f)
                    assembled.aed_error=ae=-ESTALE;
                pthread_mutex_lock(&hub.lock);
                PcmSlot *slot=&hub.ring[(++hub.sequence)%PCM_RING_COUNT];slot->sequence=hub.sequence;
                slot->pts_ns=assembled.monotonic_ns;memcpy(slot->pcm,assembled.pcm,sizeof(slot->pcm));
                assembled.sample_start=hub.snapshot.samples;hub.snapshot.samples+=SAMPLES;++hub.snapshot.frames;
                assembled.capture_epoch=hub.snapshot.capture_epoch;assembled.state=hub.snapshot.state;
                assembled.activity=ae || assembled.state!=RV1106_LISTEN_READY ? RV1106_ACTIVITY_UNKNOWN:
                    event||loud?RV1106_ACTIVITY_SOUND:RV1106_ACTIVITY_QUIET;
                pthread_cond_broadcast(&hub.ready);pthread_mutex_unlock(&hub.lock);
                if(assembled.state==RV1106_LISTEN_READY)hub_notify(&assembled);
                count=0;
            }
        }
        RK_MPI_AI_ReleaseFrame(0,0,&frame,NULL);
    }
    return NULL;
}

int rv1106_media_listen_snapshot(Rv1106ListenSnapshot *out) {
    if(!out)return -EINVAL;
    pthread_mutex_lock(&hub.lock);*out=hub.snapshot;
    out->enabled=atomic_load(&hub.enabled);out->audio_running=atomic_load(&hub.running);
    pthread_mutex_unlock(&hub.lock);return 0;
}

static void playback_clock_reset(unsigned business, uint64_t generation, uint64_t epoch) {
    pthread_mutex_lock(&g.clock_lock);
    memset(&g.playback_clock,0,sizeof(g.playback_clock));
    g.playback_clock.business=business;g.playback_clock.generation=generation;
    struct timespec reset;clock_gettime(CLOCK_MONOTONIC,&reset);
    g.playback_clock.epoch=epoch;
    g.playback_clock.reset_mono_ns=(uint64_t)reset.tv_sec*UINT64_C(1000000000)+(uint64_t)reset.tv_nsec;
    g.playback_clock.reset_mono_ms=g.playback_clock.reset_mono_ns/UINT64_C(1000000);
    g.clock_sample_ms=now_ms();
    pthread_mutex_unlock(&g.clock_lock);
}

/* Called by the playback worker while it owns AO. Querying the hardware here
 * avoids starving readers behind SendFrame's blocking play_lock. */
static void playback_clock_delivered(unsigned business, uint64_t generation,
                                     uint64_t epoch, uint32_t submitted_end, unsigned samples) {
    AO_CHN_STATE_S state={0};
    int valid=!RK_MPI_AO_QueryChnStat(0,0,&state) && state.u32ChnBusyNum<=64;
    pthread_mutex_lock(&g.clock_lock);
    g.playback_clock.business=business;g.playback_clock.generation=generation;
    g.playback_clock.epoch=epoch;g.playback_clock.submitted_end_ms=submitted_end;
    g.playback_clock.queued_ms=valid ? state.u32ChnBusyNum*20u : 0;
    g.playback_clock.consumed_end_ms=submitted_end>=g.playback_clock.queued_ms ? submitted_end-g.playback_clock.queued_ms : 0;
    g.playback_clock.valid=valid;g.clock_sample_ms=now_ms();
    uint32_t written_ms = (uint32_t)g.clock_sample_ms;
    uint32_t tail_ms = written_ms + (valid ? g.playback_clock.queued_ms : samples * 1000u / RATE);
    pthread_mutex_unlock(&g.clock_lock);
    if (business == DEVICE_BUSINESS_AI) {
        pthread_mutex_lock(&g.queue_lock);
        if (epoch == g.epoch && generation == g.generation) {
            xiaotai_audio_buffer_written(&g.ai_buffer, samples * 1000u / RATE, written_ms);
            g.ai_tail_ms = tail_ms;
        }
        pthread_mutex_unlock(&g.queue_lock);
    }
}

int rv1106_media_playback_clock(Rv1106PlaybackClock *out) {
    if(!out) return -EINVAL;
    if(pthread_mutex_trylock(&g.clock_lock)) return -EAGAIN;
    *out=g.playback_clock;
    int64_t sampled=g.clock_sample_ms;
    pthread_mutex_unlock(&g.clock_lock);
    if(!atomic_load(&g.running)) out->valid=0;
    if(out->valid) {
        int64_t elapsed=now_ms()-sampled;
        if(elapsed>0) out->queued_ms=(uint64_t)elapsed>=out->queued_ms ? 0 : out->queued_ms-(uint32_t)elapsed;
        out->consumed_end_ms=out->submitted_end_ms>=out->queued_ms ? out->submitted_end_ms-out->queued_ms : 0;
    }
    return 0;
}

static const char *setting(const char *name, const char *fallback) {
    const char *value = getenv(name);
    return value && *value ? value : fallback;
}

static atomic_int user_volume = ATOMIC_VAR_INIT(-1);
static int playback_volume(void) {
    int selected = atomic_load(&user_volume);
    if (selected >= 0) return selected;
    const char *text = getenv("LUCKFOX_PLAYBACK_VOLUME");
    if (!text) return 90;
    unsigned volume = 0, digits = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p; ++p) {
        if (*p < '0' || *p > '9' || ++digits > 3) goto invalid;
        volume = volume * 10 + (*p - '0');
        if (volume > 100) goto invalid;
    }
    if (digits) return (int)volume;
invalid:
    fprintf(stderr, "media: LUCKFOX_PLAYBACK_VOLUME must be an integer from 0 to 100\n");
    return -EINVAL;
}

int rv1106_media_get_volume(void) { return playback_volume(); }
int rv1106_media_set_volume(int percent) {
    if (percent < 0 || percent > 100) return -EINVAL;
    pthread_mutex_lock(&g.lock);
    int rc = g.ao_dev ? RK_MPI_AO_SetVolume(0, percent) : 0;
    if (!rc) atomic_store(&user_volume, percent);
    pthread_mutex_unlock(&g.lock);
    return rc ? -EIO : 0;
}

/* AO_SetVolume is the digital 0..100 setting. These separate codec controls
 * used to be adjusted only during commissioning and reverted on every boot.
 * Own their complete lifetime in the platform layer, without touching PCM or
 * changing the UI's digital volume. Caller holds g.lock throughout. */
static const char *const output_route_controls[2] = {
    "DAC LINEOUT Volume", "DAC HPMIX Volume"
};
static int output_route_mode(void) {
    const char *mode = getenv("LUCKFOX_AUDIO_OUTPUT_ROUTE");
    if (!mode || !strcmp(mode,"speaker")) return 1;
    if (!strcmp(mode,"unity")) return 2;
    if (!strcmp(mode,"preserve")) return 0;
    fprintf(stderr,"media: LUCKFOX_AUDIO_OUTPUT_ROUTE must be speaker, unity or preserve\n");
    return -EINVAL;
}
static int output_route_read(unsigned index,int *out) {
    char text[128]={0};
    if (RK_MPI_AMIX_GetControl(0,output_route_controls[index],text) ||
        !memchr(text,0,sizeof(text))) return -EIO;
    const unsigned char *p=(const unsigned char *)text;
    while (*p==' ' || *p=='\t' || *p=='\r' || *p=='\n') ++p;
    if (*p<'0' || *p>'9') return -EIO;
    unsigned value=0;
    do { value=value*10u+(*p++-'0'); if(value>30) return -EIO; } while(*p>='0'&&*p<='9');
    while (*p==' ' || *p=='\t' || *p=='\r' || *p=='\n') ++p;
    if (*p || (index==1 && (value<1 || value>2))) return -EIO;
    *out=(int)value;return 0;
}
static int output_route_write(unsigned index,int value) {
    char text[16];snprintf(text,sizeof(text),"%d",value);
    int set=RK_MPI_AMIX_SetControl(0,output_route_controls[index],text),actual=-1;
    int read=output_route_read(index,&actual);
    if (set || read || actual!=value) {
        fprintf(stderr,"media: output route verify failed control=%s requested=%d set=%d read=%d actual=%d\n",
                output_route_controls[index],value,set,read,actual);
        return -EIO;
    }
    return 0;
}
static int output_route_restore(void) {
    AudioOutputRoute *route=&g.output_route;
    if (!route->captured) return 0;
    for (int i=1;i>=0;--i) {
        unsigned bit=1u<<(unsigned)i;
        if (!(route->pending&bit)) continue;
        int actual=-1;
        if (!output_route_read((unsigned)i,&actual) && actual==route->old[i])
            route->pending&=~bit;
        else if (!output_route_write((unsigned)i,route->old[i]))
            route->pending&=~bit;
    }
    if (route->pending) {
        /* Keep the original preimage. A later start must restore it before
         * taking any new snapshot, even if management is changed to preserve. */
        fprintf(stderr,"media: output route restore incomplete pending=%u; old values retained\n",route->pending);
        return -EIO;
    }
    route->captured=0;return 0;
}
static int output_route_snapshot(void) {
    int old[2];
    if (g.output_route.captured) return -EBUSY;
    for (unsigned i=0;i<2;++i) {
        if (output_route_read(i,&old[i])) {
            fprintf(stderr,"media: output route snapshot unavailable control=%s; no route writes\n",output_route_controls[i]);
            return -EIO;
        }
    }
    g.output_route.old[0]=old[0];g.output_route.old[1]=old[1];
    g.output_route.captured=1;g.output_route.pending=3;
    return 0;
}
static int output_route_apply(int mode) {
    if (!mode) return 0;
    int desired[2]={mode==1?30:26,mode==1?2:1};
    if (!g.output_route.captured) return -EIO;
    for (unsigned i=0;i<2;++i) {
        int actual=-1;
        if (output_route_read(i,&actual) ||
            (actual!=desired[i] && output_route_write(i,desired[i]))) {
            /* SetControl may change a control and still report an error.
             * Restore both saved controls, not only the successful writes. */
            (void)output_route_restore();return -EIO;
        }
    }
    return 0;
}

static int voip_encoder_rotation(void) {
    const char *text = getenv("LUCKFOX_VOIP_ENCODER_ROTATION");
    if (!text || !strcmp(text, "0")) return ROTATION_0;
    if (!strcmp(text, "90")) return ROTATION_90;
    if (!strcmp(text, "180")) return ROTATION_180;
    if (!strcmp(text, "270")) return ROTATION_270;
    fprintf(stderr, "media: LUCKFOX_VOIP_ENCODER_ROTATION must be 0, 90, 180 or 270\n");
    return -EINVAL;
}

static int audio_codec(const char *name) {
    if (!name) return -1;
    if (!strcmp(name, "opus_16khz") || !strcmp(name, "opus_16k")) return TIRTC_AUDIO_OPUS;
    if (!strcmp(name, "pcm_s16le_16khz") || !strcmp(name, "pcm_16k")) return TIRTC_AUDIO_PCM;
    if (!strcmp(name, "alaw_16khz") || !strcmp(name, "g711a_16k") || !strcmp(name, "g711a_16khz")) return TIRTC_AUDIO_ALAW;
    if (!strcmp(name, "alaw_8khz") || !strcmp(name, "g711a_8k") || !strcmp(name, "g711a_8khz")) return TIRTC_AUDIO_ALAW;
    return -1;
}

static void reset_capture_filter(Source *source) {
    memset(source->decimate_history, 0, sizeof(source->decimate_history));
    source->decimate_at = source->decimate_phase = 0;
}

static int downsample_16k_8k(Source *source, const int16_t *input, size_t count,
                            int16_t *output, size_t capacity) {
    if (!source || !input || !output || count > SAMPLES ||
        (count + source->decimate_phase) / 2 > capacity) return -EINVAL;
    /* 63-tap Hamming-windowed sinc, cutoff3500Hz at16kHz. Q15 coefficients
     * sum exactly32768. Group delay31 input samples (1.9375ms). Measured
     * response: <0.1dB through3kHz, >50dB rejection at/above4kHz.
     * Keep history across packets; clear it on capture discontinuities. */
    static const int16_t taps[63] = {
        -26,-11,27,27,-25,-51,13,83,20,-113,-82,125,174,-94,-283,0,
        385,174,-438,-430,392,756,-186,-1118,-259,1475,1093,-1777,-2833,1979,10216,
        14342,
        10216,1979,-2833,-1777,1093,1475,-259,-1118,-186,756,392,-430,-438,174,385,
        0,-283,-94,174,125,-82,-113,20,83,13,-51,-25,27,27,-11,-26
    };
    size_t produced = 0;
    for (size_t i = 0; i < count; ++i) {
        source->decimate_history[source->decimate_at] = input[i];
        source->decimate_at = (source->decimate_at + 1) % 63;
        source->decimate_phase ^= 1;
        if (source->decimate_phase) continue;
        int64_t sum = 0;
        unsigned at = source->decimate_at;
        for (unsigned t = 0; t < 63; ++t) {
            at = at ? at - 1 : 62;
            sum += (int32_t)taps[t] * source->decimate_history[at];
        }
        int64_t sample = sum >= 0 ? (sum + 16384) / 32768 : -((-sum + 16384) / 32768);
        if (sample > INT16_MAX) sample = INT16_MAX;
        if (sample < INT16_MIN) sample = INT16_MIN;
        output[produced++] = (int16_t)sample;
    }
    return (int)produced;
}

static uint8_t linear_to_alaw(int16_t sample) {
    int x = sample, mask, seg = 0;
    if (x >= 0) mask = 0xd5;
    else { mask = 0x55; x = -x - 1; }
    if (x > 32767) x = 32767;
    if (x < 256) return (uint8_t)((x >> 4) ^ mask);
    for (int y = x >> 8; y; y >>= 1) ++seg;
    return (uint8_t)(((seg << 4) | ((x >> (seg + 3)) & 15)) ^ mask);
}

static int16_t alaw_to_linear(uint8_t value) {
    value ^= 0x55;
    int x = (value & 15) << 4, seg = (value & 0x70) >> 4;
    if (seg == 0) x += 8;
    else { x += 0x108; if (seg > 1) x <<= seg - 1; }
    return (int16_t)((value & 0x80) ? x : -x);
}

static int decode_alaw_8k_16k(const uint8_t *data, size_t count, int16_t *pcm, size_t capacity) {
    if (!data || !pcm || !count || count > capacity / 2) return -EINVAL;
    /* Packet-local linear interpolation with a replicated last endpoint.
     * No filter history can survive interruption or a business generation. */
    for (size_t i = 0; i < count; ++i) {
        int current = alaw_to_linear(data[i]);
        int next = i + 1 < count ? alaw_to_linear(data[i + 1]) : current;
        pcm[i * 2] = (int16_t)current;
        pcm[i * 2 + 1] = (int16_t)((current + next) / 2);
    }
    return (int)(count * 2);
}

typedef struct { int pid; unsigned long long start_ticks; } RestoreLease;

static int prepare_restore_directory(void) {
    if (geteuid() != 0) return -EPERM;
    if (mkdir(RESTORE_DIRECTORY, 0700) && errno != EEXIST) return -errno;
    struct stat info;
    if (lstat(RESTORE_DIRECTORY, &info)) return -errno;
    if (!S_ISDIR(info.st_mode) || info.st_uid != 0 || (info.st_mode & 0777) != 0700) return -EPERM;
    return 0;
}

static int process_start_ticks(int pid, unsigned long long *ticks) {
    char path[64], line[2048];
    snprintf(path, sizeof(path), "/proc/%d/stat", pid);
    FILE *file = fopen(path, "r");
    if (!file) return -errno;
    int present = fgets(line, sizeof(line), file) != NULL;
    fclose(file);
    char *end_comm = present ? strrchr(line, ')') : NULL;
    if (!end_comm || end_comm[1] != ' ') return -EPROTO;
    char *save = NULL, *token = strtok_r(end_comm + 2, " ", &save);
    for (int field = 3; token && field < 22; ++field) token = strtok_r(NULL, " ", &save);
    if (!token) return -EPROTO;
    char *end = NULL;
    errno = 0;
    *ticks = strtoull(token, &end, 10);
    return errno || !end || *end || !*ticks ? -EPROTO : 0;
}

static int process_is_live(int pid) {
    /* Restored OEM children belong to this process until it exits. Reap only
     * the selected PID; kill(pid, 0) alone incorrectly treats zombies as live. */
    pid_t reaped;
    do { reaped = waitpid(pid, NULL, WNOHANG); } while (reaped < 0 && errno == EINTR);
    if (reaped == pid) return 0;
    char path[64], line[2048];
    snprintf(path, sizeof(path), "/proc/%d/stat", pid);
    FILE *file = fopen(path, "r");
    if (!file) return errno == ENOENT ? 0 : -errno;
    int present = fgets(line, sizeof(line), file) != NULL;
    fclose(file);
    char *end_comm = present ? strrchr(line, ')') : NULL;
    if (!end_comm || end_comm[1] != ' ') return -EPROTO;
    return end_comm[2] != 'Z' && end_comm[2] != 'X';
}

static int parse_lease(const char *text, size_t size, RestoreLease *lease) {
    const char prefix[] = "luckfox-media-v1 ";
    char buffer[128], expected[128];
    if (size >= sizeof(buffer) || size < sizeof(prefix) ||
        memcmp(text, prefix, sizeof(prefix) - 1)) return -EPROTO;
    memcpy(buffer, text, size); buffer[size] = 0;
    char *end = NULL;
    errno = 0;
    long pid = strtol(buffer + sizeof(prefix) - 1, &end, 10);
    if (errno || !end || *end != ' ' || pid <= 1 || pid > INT_MAX) return -EPROTO;
    const char *tick_text = end + 1;
    if (*tick_text < '0' || *tick_text > '9') return -EPROTO;
    errno = 0;
    unsigned long long ticks = strtoull(tick_text, &end, 10);
    if (errno || !end || *end != '\n' || !ticks) return -EPROTO;
    int length = snprintf(expected, sizeof(expected), "luckfox-media-v1 %ld %llu\n", pid, ticks);
    if (size != (size_t)length || memcmp(text, expected, size)) return -EPROTO;
    *lease = (RestoreLease){(int)pid, ticks};
    return 1;
}

static int lease_read(RestoreLease *lease) {
    int result = prepare_restore_directory();
    if (result) return result;
    int fd = open(RESTORE_MARKER, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return errno == ENOENT ? 0 : -errno;
    struct stat info;
    if (fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_uid != 0 ||
        (info.st_mode & 0777) != 0600 || info.st_size <= 0 || info.st_size >= 128) {
        close(fd); return -EPERM;
    }
    char text[128] = {0};
    ssize_t size = read(fd, text, sizeof(text) - 1);
    close(fd);
    if (size != info.st_size) return -EPROTO;
    return parse_lease(text, (size_t)size, lease);
}

static int lease_write(int pid) {
    int result = prepare_restore_directory();
    if (result) return result;
    RestoreLease lease = {.pid = pid};
    if ((result = process_start_ticks(pid, &lease.start_ticks))) return result;
    char temporary[] = RESTORE_DIRECTORY "/restore-rkipc.XXXXXX";
    int fd = mkstemp(temporary);
    if (fd < 0) return -errno;
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    char text[128];
    int length = snprintf(text, sizeof(text), "luckfox-media-v1 %d %llu\n", pid, lease.start_ticks);
    result = 0;
    if (fchmod(fd, 0600) || write(fd, text, length) != length || fsync(fd)) result = -EIO;
    close(fd);
    if (!result && rename(temporary, RESTORE_MARKER)) result = -errno;
    if (result) unlink(temporary);
    if (!result) {
        int directory = open(RESTORE_DIRECTORY, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (directory < 0) return -errno;
        if (fsync(directory)) result = -errno;
        close(directory);
    }
    return result;
}

static int lease_clear(void) {
    if (unlink(RESTORE_MARKER) && errno != ENOENT) return -errno;
    return 0;
}

static int open_media_lock(void) {
    int fd = open("/tmp/luckfox-tirtc-media.lock", O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return -errno;
    struct stat info;
    if (fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_uid != 0 || (info.st_mode & 0777) != 0600) {
        close(fd); return -EPERM;
    }
    if (flock(fd, LOCK_EX | LOCK_NB)) { int result = -errno; close(fd); return result; }
    return fd;
}

static int find_rkipc(void) {
    DIR *dir = opendir("/proc");
    if (!dir) return -errno;
    struct dirent *entry;
    int found = 0;
    while ((entry = readdir(dir))) {
        char *end, path[64], comm[64];
        long pid = strtol(entry->d_name, &end, 10);
        if (*end || pid <= 1) continue;
        snprintf(path, sizeof(path), "/proc/%ld/comm", pid);
        FILE *file = fopen(path, "r");
        if (!file) continue;
        int match = fgets(comm, sizeof(comm), file) && !strcmp(comm, "rkipc\n");
        fclose(file);
        if (match) {
            int live = process_is_live((int)pid);
            if (live < 0) { found = live; break; }
            if (!live) continue;
            if (found) { found = -EBUSY; break; }
            found = (int)pid;
        }
    }
    closedir(dir);
    return found;
}

static int validate_rkipc(int pid) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/exe", pid);
    ssize_t n = readlink(path, g.rkipc_exe, sizeof(g.rkipc_exe) - 1);
    if (n <= 0) return -errno;
    g.rkipc_exe[n] = 0;
    if (strcmp(g.rkipc_exe, RKIPC_EXECUTABLE)) return -EPERM;
    snprintf(path, sizeof(path), "/proc/%d/cmdline", pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -errno;
    n = read(fd, g.rkipc_args, sizeof(g.rkipc_args) - 1);
    close(fd);
    if (n <= 0 || n == sizeof(g.rkipc_args) - 1) return -E2BIG;
    g.rkipc_args[n] = 0;
    size_t offset = 0, argc = 0;
    while (offset < (size_t)n && argc < 31) {
        g.rkipc_argv[argc++] = g.rkipc_args + offset;
        offset += strlen(g.rkipc_args + offset) + 1;
    }
    if (offset < (size_t)n) return -E2BIG;
    g.rkipc_argv[argc] = NULL;
    if (argc != 3 || (strcmp(g.rkipc_argv[0], "rkipc") && strcmp(g.rkipc_argv[0], RKIPC_EXECUTABLE) && strcmp(g.rkipc_argv[0], "/usr/bin/rkipc")) ||
        strcmp(g.rkipc_argv[1], "-a") || strcmp(g.rkipc_argv[2], RKIPC_IQ)) return -EPERM;
    return 0;
}

static int stop_rkipc_with_wait(unsigned attempts) {
    RestoreLease old_lease;
    int result = lease_read(&old_lease);
    if (result < 0) return result;
    int pid = find_rkipc();
    if (pid < 0) return pid;
    if (!pid) {
        /* Adopt an interrupted handoff if a caller did not run recover first. */
        if (result == 1) { g.rkipc_stopped = 1; g.rkipc_pid = old_lease.pid; }
        return 0;
    }
    if ((result = validate_rkipc(pid))) return result;
    if ((result = lease_write(pid))) return result;
    if (kill(pid, SIGTERM) && errno != ESRCH) {
        result = -errno; lease_clear(); return result;
    }
    g.rkipc_stopped = 1;
    g.rkipc_pid = pid;
    for (unsigned i = 0; i < attempts; ++i) {
        int live = process_is_live(pid);
        if (live < 0) return live;
        if (!live) {
            fprintf(stderr, "media: stopped rkipc pid %d; will restore on release\n", pid);
            return 0;
        }
        usleep(50000);
    }
    return -EBUSY;
}

static int stop_rkipc(void) { return stop_rkipc_with_wait(200); }

static int restore_rkipc(void) {
    if (!g.rkipc_stopped) return 0;
    int existing = find_rkipc();
    if (existing < 0) return existing;
    if (existing > 0 && existing != g.rkipc_pid) {
        int result = validate_rkipc(existing);
        if (result) return result;
        g.rkipc_stopped = 0;
        return lease_clear();
    }
    /* Never run libc polling in a child forked from a multithreaded app.
     * A still-terminating OEM is left to the next explicit recovery attempt. */
    if (existing > 0) return -EAGAIN;
    long fd_limit = sysconf(_SC_OPEN_MAX);
    if (fd_limit < 3 || fd_limit > INT_MAX) return -EOVERFLOW;
    char *const restore_args[] = {RKIPC_EXECUTABLE, "-a", RKIPC_IQ, NULL};
    /* Match the OEM RkEnv.sh environment, without inheriting app credentials,
     * LD_PRELOAD or the app's private library search path. */
    char *const restore_env[] = {
        "HOME=/oem",
        "PATH=/usr/bin:/usr/sbin:/bin:/sbin:/oem:/oem/bin:/oem/usr/bin:/oem/sbin:/oem/usr/sbin",
        "LD_LIBRARY_PATH=/oem/usr/lib:/oem/lib", "LANG=C", "TZ=CST-8", NULL
    };
    pid_t pid = fork();
    if (!pid) {
        setsid();
        if (chdir("/")) _exit(126);
        int fd = open("/dev/null", O_RDWR);
        if (fd < 0) _exit(126);
        if (dup2(fd, 0) < 0 || dup2(fd, 1) < 0 || dup2(fd, 2) < 0) _exit(126);
        if (fd > 2) close(fd);
        /* SDK-owned sockets are not necessarily CLOEXEC. Close all inherited
         * descriptors; the parent keeps the flock until exec is observed. */
        for (int inherited = 3; inherited < fd_limit; ++inherited) close(inherited);
        execve(RKIPC_EXECUTABLE, restore_args, restore_env);
        _exit(127);
    }
    if (pid < 0) return -errno;
    g.rkipc_stopped = 0;
    /* Confirm exec to the fixed executable before clearing persistent intent.
     * Reap failed children even though their comm never became 'rkipc'. */
    for (unsigned i = 0; i < 40; ++i) {
        int current = find_rkipc();
        if (current == pid && validate_rkipc(current) == 0) {
            fprintf(stderr, "media: restored rkipc pid %ld\n", (long)pid);
            return lease_clear();
        }
        int live = process_is_live(pid);
        if (live <= 0) return live ? live : -ECHILD;
        usleep(50000);
    }
    /* An unconfirmed child must not outlive the lease and later race a new
     * recovery. It is our own fork, not an unrelated OEM instance. */
    if (kill(pid, SIGKILL) && errno != ESRCH) return -errno;
    pid_t reaped;
    do { reaped = waitpid(pid, NULL, 0); } while (reaped < 0 && errno == EINTR);
    fprintf(stderr, "media: rkipc exec child %ld timed out; marker retained\n", (long)pid);
    return -EAGAIN;
}

int rv1106_media_recover(void) {
    pthread_mutex_lock(&g.lock);
    int result = -EBUSY, fd = -1;
    if (atomic_load(&g.business) || g.lock_fd >= 0) goto done;
    fd = open_media_lock();
    if (fd < 0) { result = fd; goto done; }
    RestoreLease lease;
    result = lease_read(&lease);
    if (result <= 0) goto done;
    int pid = find_rkipc();
    if (pid < 0) { result = pid; goto done; }
    if (pid > 0) {
        if ((result = validate_rkipc(pid))) goto done;
        unsigned long long ticks;
        if ((result = process_start_ticks(pid, &ticks))) goto done;
        if (pid != lease.pid || ticks != lease.start_ticks) { result = lease_clear(); goto done; }
        /* Complete the recorded handoff if the owner died before TERM, or
         * wait for the already-terminating same instance. Never signal a reused PID. */
        if (kill(pid, SIGTERM) && errno != ESRCH) { result = -errno; goto done; }
        unsigned i;
        for (i = 0; i < 200; ++i) {
            int live = process_is_live(pid);
            if (live < 0) { result = live; goto done; }
            if (!live) break;
            usleep(50000);
        }
        if (i == 200) { result = -EBUSY; goto done; }
    }
    g.rkipc_pid = lease.pid; g.rkipc_stopped = 1;
    result = restore_rkipc();
done:
    if (fd >= 0) close(fd);
    pthread_mutex_unlock(&g.lock);
    return result;
}

/* Ultra W's speaker uses TX left. Mode2 loops TX right back into the AEC.
 * Keep a single gain for each PCM frame so loud peaks retain their shape. */
static void pack_ao_stereo(int16_t *stereo, const int16_t *mono, unsigned count,
                           unsigned business) {
    int gain_q15 = 32768;
    if (business == DEVICE_BUSINESS_AI || business == DEVICE_BUSINESS_VOIP) {
        int peak = 0;
        for (unsigned i = 0; i < count; ++i) {
            int magnitude = abs((int)mono[i]);
            if (magnitude > peak) peak = magnitude;
        }
        if (peak <= INT16_MAX / 2) gain_q15 = 65536; /* +6.02 dB */
        else if (peak < INT16_MAX) gain_q15 = (INT16_MAX * 32768) / peak;
    }
    for (unsigned i = 0; i < count; ++i) {
        stereo[2 * i] = mono[i];
        stereo[2 * i + 1] = (int16_t)((int32_t)mono[i] * gain_q15 / 32768);
    }
}

static int ao_send(const int16_t *mono, unsigned count, int live, uint32_t received_ms) {
    AUDIO_FRAME_S frame = {0};
    MB_BLK block = NULL;
    unsigned bytes = count * 2 * sizeof(int16_t);
    CHECK_RK(RK_MPI_SYS_MmzAlloc(&block, NULL, NULL, bytes));
    int16_t *stereo = RK_MPI_MB_Handle2VirAddr(block);
    if (!stereo) { RK_MPI_MB_ReleaseMB(block); return -EIO; }
    pack_ao_stereo(stereo, mono, count, atomic_load(&g.business));
    frame.pMbBlk = block;
    frame.u32Len = bytes;
    frame.enBitWidth = AUDIO_BIT_WIDTH_16;
    frame.enSoundMode = AUDIO_SOUND_MODE_STEREO;
    int64_t now = now_ms();
    int wait_ms = 100;
    if (live) {
        if (xiaotai_media_expired((uint32_t)now, received_ms, XIAOTAI_LIVE_RX_MS)) {
            RK_MPI_MB_ReleaseMB(block);
            return -ETIME;
        }
        /* At age budget-1 the frame can still be accepted immediately. */
        uint32_t remaining = XIAOTAI_LIVE_RX_MS - 1u - ((uint32_t)now - received_ms);
        if (remaining < (uint32_t)wait_ms) wait_ms = (int)remaining;
    }
    frame.u64TimeStamp = (RK_U64)now * 1000;
    int result = RK_MPI_AO_SendFrame(0, 0, &frame, wait_ms);
    /* SendFrame retains a reference while AO consumes the asynchronous frame. */
    RK_MPI_MB_ReleaseMB(block);
    if (live && (result == RK_ERR_AO_BUF_FULL || result == RK_ERR_AO_BUSY ||
                 result == -EAGAIN || result == -ETIMEDOUT)) return -EAGAIN;
    return result ? -EIO : 0;
}
/* g.lock: publish AI callback acceptance only after graph and a silent first
 * AO write succeeded. Legacy source startup uses the same boundary, so a late
 * explicit prepare never has to re-prime already committed network packets. */
static int finish_ai_output_prepare(void) {
    if(atomic_load(&g.business)!=DEVICE_BUSINESS_AI || atomic_load(&g.ai_output_ready))return 0;
    pthread_mutex_lock(&g.play_lock);
    const int16_t silence[SAMPLES]={0};
    int result=ao_send(silence,SAMPLES,0,0);
    if(!result)atomic_store(&g.ai_output_ready,1);
    pthread_mutex_unlock(&g.play_lock);return result;
}

#define PROMPT_CANCELLED (1u << 31)
void rv1106_media_prompt_cancel(uint64_t token) {
    if(!token || token>=PROMPT_CANCELLED)return;
    unsigned expected=(unsigned)token;
    if(atomic_compare_exchange_strong(&g.prompt_token,&expected,expected|PROMPT_CANCELLED))
        pthread_cond_signal(&g.queue_ready);
}
static void prompt_preempt(void) {
    unsigned token=atomic_load(&g.prompt_token);
    if(token && !(token&PROMPT_CANCELLED))rv1106_media_prompt_cancel(token);
}
/* play_lock held. Run before a subsequent RTC write, never after it. */
static void prompt_flush_cancelled(void) {
    unsigned token=atomic_load(&g.prompt_token);
    if(token&PROMPT_CANCELLED) {
        if(g.ao_chn)RK_MPI_AO_ClearChnBuf(0,0);
        (void)atomic_compare_exchange_strong(&g.prompt_token,&token,0);
    }
}
int rv1106_media_prompt_begin(uint64_t *token) {
    if(!token)return -EINVAL;
    *token=0;
    if(pthread_mutex_trylock(&g.lock))return -EAGAIN;
    int rc=-EBUSY;
    if(g.transitioning || !atomic_load(&hub.enabled) || !g.ai_chn || !g.ao_chn ||
       !atomic_load(&g.running) || atomic_load(&g.business)>DEVICE_BUSINESS_STREAM ||
       atomic_load(&g.prompt_token) || atomic_load(&g.playback_error))goto done;
    if(pthread_mutex_trylock(&g.play_lock)){rc=-EAGAIN;goto done;}
    pthread_mutex_lock(&g.queue_lock);
    AO_CHN_STATE_S state={0};
    if(!g.count && !atomic_load(&g.prompt_inflight) && !atomic_load(&hub.playback_block) &&
       !RK_MPI_AO_QueryChnStat(0,0,&state) && !state.u32ChnBusyNum) {
        if(g.prompt_serial==PROMPT_CANCELLED-1)rc=-EOVERFLOW;
        else {
            *token=++g.prompt_serial;
            atomic_store(&g.prompt_token,(unsigned)*token);
            atomic_store(&hub.playback_block,1);
            atomic_fetch_add(&hub.playback_started,1);
            rc=0;
        }
    }
    pthread_mutex_unlock(&g.queue_lock);
    pthread_mutex_unlock(&g.play_lock);
done:
    pthread_mutex_unlock(&g.lock);return rc;
}
int rv1106_media_prompt_write(uint64_t token,const int16_t *pcm,size_t samples) {
    if(!token || token>=PROMPT_CANCELLED || !pcm || !samples || samples>SAMPLES)return -EINVAL;
    if(pthread_mutex_trylock(&g.queue_lock))return -EAGAIN;
    int rc=0;
    if(atomic_load(&g.prompt_token)!=(unsigned)token || !atomic_load(&g.running) ||
       !atomic_load(&hub.enabled) || atomic_load(&g.business)>DEVICE_BUSINESS_STREAM)rc=-ECANCELED;
    else if(atomic_load(&g.playback_error))rc=-EIO;
    else if(g.count==QUEUE_COUNT || samples>QUEUE_SAMPLES_MAX-g.queued_samples)rc=-ENOBUFS;
    else {
        AudioItem *item=&g.queue[(g.head+g.count)%QUEUE_COUNT];
        item->length=samples*2;item->media=TIRTC_AUDIO_PCM;item->flags=TIRTC_AUDIOSAMPLE_16K16B1C;
        item->epoch=g.epoch;item->generation=0;item->timestamp_ms=0;item->prompt_token=(unsigned)token;
        item->business=DEVICE_BUSINESS_NONE;item->received_ms=0;
        item->samples=(unsigned)samples;
        for(size_t i=0;i<samples;++i){item->data[2*i]=(unsigned char)pcm[i];item->data[2*i+1]=(unsigned char)((uint16_t)pcm[i]>>8);}
        ++g.count;g.queued_samples+=(unsigned)samples;
        atomic_store(&hub.playback_block,1);pthread_cond_signal(&g.queue_ready);
    }
    pthread_mutex_unlock(&g.queue_lock);return rc;
}
int rv1106_media_prompt_end(uint64_t token) {
    if(!token || token>=PROMPT_CANCELLED)return -EINVAL;
    int64_t deadline=now_ms()+2000;
    while(now_ms()<deadline) {
        if(atomic_load(&g.prompt_token)!=(unsigned)token)return -ECANCELED;
        if(atomic_load(&g.playback_error)){rv1106_media_prompt_cancel(token);return -EIO;}
        if(!pthread_mutex_trylock(&g.play_lock)) {
            pthread_mutex_lock(&g.queue_lock);
            if(atomic_load(&g.prompt_token)!=(unsigned)token || !atomic_load(&g.running)) {
                pthread_mutex_unlock(&g.queue_lock);pthread_mutex_unlock(&g.play_lock);return -ECANCELED;
            }
            AO_CHN_STATE_S state={0};
            if(!g.count && !atomic_load(&g.prompt_inflight) && !RK_MPI_AO_QueryChnStat(0,0,&state) && !state.u32ChnBusyNum) {
                unsigned expected=(unsigned)token;
                int ended=atomic_compare_exchange_strong(&g.prompt_token,&expected,0);
                if(ended)atomic_store(&hub.playback_block,0);
                pthread_mutex_unlock(&g.queue_lock);pthread_mutex_unlock(&g.play_lock);
                return ended?0:-ECANCELED;
            }
            pthread_mutex_unlock(&g.queue_lock);pthread_mutex_unlock(&g.play_lock);
        }
        struct timespec pause={0,10000000};nanosleep(&pause,NULL);
    }
    rv1106_media_prompt_cancel(token);return -ETIMEDOUT;
}

/* queue_lock owns the FIFO and AI watermarks. The worker copies its packet
 * before releasing the lock; ingress may only reclaim pending packets. */
static void playback_queue_reset(void) {
    ++g.epoch;
    g.head = g.count = g.queued_samples = 0;
    xiaotai_audio_buffer_reset(&g.ai_buffer);
    g.ai_round_ended = 0;
    g.ai_tail_ms = (uint32_t)now_ms();
}

static void playback_ai_round(uint64_t generation, int ended) {
    pthread_mutex_lock(&g.queue_lock);
    if (generation && generation == g.generation && atomic_load(&g.business) == DEVICE_BUSINESS_AI) {
        if (!ended && g.ai_round_ended) xiaotai_audio_buffer_begin_round(&g.ai_buffer);
        g.ai_round_ended = ended;
        pthread_cond_signal(&g.queue_ready);
    }
    pthread_mutex_unlock(&g.queue_lock);
}

/* The worker clears playback_block only after the last packet has left
 * the FIFO, its AO write has finished and the driver reports no busy buffers. */
static int playback_ai_drained(uint64_t generation) {
    pthread_mutex_lock(&g.queue_lock);
    int drained = generation && generation == g.generation &&
        atomic_load(&g.business) == DEVICE_BUSINESS_AI && !g.count &&
        !atomic_load(&hub.playback_block);
    pthread_mutex_unlock(&g.queue_lock);
    return drained;
}

static int playback_queue_ready(void) {
    if (atomic_load(&g.business) != DEVICE_BUSINESS_AI) return g.count != 0;
    uint32_t now = (uint32_t)now_ms();
    return xiaotai_audio_buffer_ready(&g.ai_buffer, now, g.queued_samples * 1000u / RATE,
        g.count ? g.queue[g.head].received_ms : now, g.ai_tail_ms, g.ai_round_ended,
        g.count == QUEUE_COUNT || g.queued_samples >= QUEUE_SAMPLES_MAX);
}

static void playback_pop(void) {
    g.queued_samples -= g.queue[g.head].samples;
    g.head = (g.head + 1) % QUEUE_COUNT;
    --g.count;
}

static int playback_admit(DeviceBusiness business, unsigned samples) {
    if (xiaotai_media_overflow(business == DEVICE_BUSINESS_AI) == XIAOTAI_QUEUE_REJECT_NEW) {
        return g.count == QUEUE_COUNT || samples > QUEUE_SAMPLES_MAX - g.queued_samples ? -ENOBUFS : 0;
    }
    uint32_t now = (uint32_t)now_ms();
    while (g.count && (g.count >= XIAOTAI_LIVE_RX_SLOTS ||
           (g.queued_samples + samples) * 1000u > XIAOTAI_LIVE_RX_MS * RATE ||
           xiaotai_media_expired(now, g.queue[g.head].received_ms, XIAOTAI_LIVE_RX_MS))) {
        playback_pop();
    }
    return 0;
}

static void *playback_worker(void *unused) {
    (void)unused;
    AudioItem item;
    int64_t decode_error_log_at = 0;
    int16_t pcm[1920];
    while (atomic_load(&g.running)) {
        pthread_mutex_lock(&g.queue_lock);
        while (atomic_load(&g.running) && !playback_queue_ready()) {
            struct timespec wait;clock_gettime(CLOCK_MONOTONIC,&wait);
            wait.tv_nsec+=20000000;if(wait.tv_nsec>=1000000000){++wait.tv_sec;wait.tv_nsec-=1000000000;}
            pthread_cond_timedwait(&g.queue_ready,&g.queue_lock,&wait);
            if(!g.count && atomic_load(&hub.playback_block)) {
                pthread_mutex_unlock(&g.queue_lock);
                pthread_mutex_lock(&g.play_lock);
                prompt_flush_cancelled();
                AO_CHN_STATE_S state={0};int queried=RK_MPI_AO_QueryChnStat(0,0,&state);
                pthread_mutex_lock(&g.queue_lock);
                /* queue_lock makes this atomic against first accepted packet.
                 * play_lock excludes an in-flight AO write and flush. */
                if(!queried && !state.u32ChnBusyNum && !g.count)atomic_store(&hub.playback_block,0);
                pthread_mutex_unlock(&g.queue_lock);pthread_mutex_unlock(&g.play_lock);
                pthread_mutex_lock(&g.queue_lock);
            }
        }
        if (!atomic_load(&g.running)) { pthread_mutex_unlock(&g.queue_lock); break; }
        item = g.queue[g.head];
        atomic_store(&g.prompt_inflight,item.prompt_token);
        playback_pop();
        pthread_mutex_unlock(&g.queue_lock);
        /* flush holds this lock until AO and decoder reset are complete. */
        pthread_mutex_lock(&g.play_lock);
        prompt_flush_cancelled();
        pthread_mutex_lock(&g.queue_lock);
        int stale = item.epoch != g.epoch ||
            (item.prompt_token && atomic_load(&g.prompt_token)!=item.prompt_token);
        pthread_mutex_unlock(&g.queue_lock);
        int live = !item.prompt_token && item.business != DEVICE_BUSINESS_AI;
        if (!stale && atomic_load(&g.running) &&
            !(live && xiaotai_media_expired((uint32_t)now_ms(), item.received_ms, XIAOTAI_LIVE_RX_MS))) {
            int samples = -1;
            if (item.media == TIRTC_AUDIO_OPUS) samples = opus_decode(g.decoder, item.data, item.length, pcm, 1920, 0);
            else if (item.media == TIRTC_AUDIO_PCM) {
                samples = item.length / 2;
                for (int i = 0; i < samples; ++i) pcm[i] = (int16_t)(item.data[i * 2] | (item.data[i * 2 + 1] << 8));
            } else if (item.media == TIRTC_AUDIO_ALAW) {
                if (item.flags == TIRTC_AUDIOSAMPLE_8K16B1C)
                    samples = decode_alaw_8k_16k(item.data, item.length, pcm, 1920);
                else {
                    samples = item.length;
                    for (int i = 0; i < samples; ++i) pcm[i] = alaw_to_linear(item.data[i]);
                }
            }
            if (samples > 0) {
                for (int at = 0; at < samples; at += SAMPLES) {
                    if(item.prompt_token && atomic_load(&g.prompt_token)!=item.prompt_token)break;
                    unsigned take = samples - at > SAMPLES ? SAMPLES : samples - at;
                    int sent = ao_send(pcm + at, take, live, item.received_ms);
                    if (sent == -ETIME || sent == -EAGAIN) break;
                    if (sent) {
                        if (!atomic_exchange(&g.playback_error, sent))
                            fprintf(stderr, "media: AO playback failed %d\n", sent);
                        break;
                    }
                    if(!item.prompt_token)playback_clock_delivered(item.business,item.generation,item.epoch,
                        item.timestamp_ms+(uint32_t)((at+take)*1000u/RATE),take);
                }
            } else {
                int64_t now = now_ms();
                if (now >= decode_error_log_at) {
                    fprintf(stderr, "media: invalid audio packet (%d)\n", samples);
                    decode_error_log_at = now + 5000;
                }
            }
        }
        atomic_store(&g.prompt_inflight,0);
        pthread_mutex_unlock(&g.play_lock);
    }
    return NULL;
}

static int enable_aed(void) {
    if(atomic_load(&g.aed_enabled))return 0;
    AI_AED_CONFIG_S aed={.fSnrDB=10.0f,.fLsdDB=-10.0f,.s32Policy=1,.fSmoothParam=0.9f};
    int rc=RK_MPI_AI_SetAedAttr(0,0,&aed);
    if(rc)return -EIO;
    rc=RK_MPI_AI_EnableAed(0,0);
    if(rc) {
        /* Channel is still disabled: cancel a partially prepared detector,
         * leaving the independently configured AI/VQE path usable. */
        int cleanup=RK_MPI_AI_DisableAed(0,0);
        fprintf(stderr,"media: optional AED enable failed=%d cleanup=%d\n",rc,cleanup);
        return -EIO;
    }
    atomic_store(&g.aed_enabled,1);return 0;
}
static int start_audio_internal(int preparing) {
    pthread_once(&hub_once,hub_initialize);
    /* This SDK crashes when AED is hot-configured after EnableChn (verified
     * with exclusive hardware probe). Only attach/detach consumers here. */
    if (g.ai_chn) {
        /* A failed legacy listener can leave its channel flag set before the
         * decoder/threads exist. Never publish that partial AI graph ready. */
        if(atomic_load(&g.business)==DEVICE_BUSINESS_AI &&
           (!g.sys || !g.ao_chn || !g.decoder || !g.worker_started || !hub.started ||
            !atomic_load(&g.running) || !atomic_load(&hub.running) ||
            atomic_load(&g.playback_error)))return -EIO;
        return preparing?0:finish_ai_output_prepare();
    }
    int route_mode=output_route_mode();
    if (route_mode<0) return route_mode;
    if (g.output_route.captured && output_route_restore()) return -EIO;
    int output_volume = playback_volume();
    if (output_volume < 0) return output_volume;
    const char *vqe_file = setting("LUCKFOX_VQE_CONFIG", "/oem/usr/share/vqefiles/config_aivqe.json");
    if (access(vqe_file, R_OK)) { fprintf(stderr, "media: VQE config unavailable: %s\n", vqe_file); return -ENOENT; }
    if (route_mode && output_route_snapshot()) return -EIO;
    if (!RK_MPI_AMIX_GetControl(0, "I2STDM Digital Loopback Mode", g.old_loopback)) g.loopback_saved = 1;
    CHECK_RK(RK_MPI_AMIX_SetControl(0, "I2STDM Digital Loopback Mode", "Mode2"));
    AIO_ATTR_S attr = {0};
    snprintf((char *)attr.u8CardName, sizeof(attr.u8CardName), "%s", "hw:0,0");
    attr.soundCard.channels = 2;
    attr.soundCard.sampleRate = RATE;
    attr.soundCard.bitWidth = AUDIO_BIT_WIDTH_16;
    attr.enSamplerate = AUDIO_SAMPLE_RATE_16000;
    attr.enBitwidth = AUDIO_BIT_WIDTH_16;
    attr.enSoundmode = AUDIO_SOUND_MODE_STEREO;
    attr.u32FrmNum = 4;
    attr.u32PtNumPerFrm = SAMPLES;
    attr.u32ChnCnt = 2;
    CHECK_RK(RK_MPI_AO_SetPubAttr(0, &attr));
    CHECK_RK(RK_MPI_AO_Enable(0)); g.ao_dev = 1;
    CHECK_RK(RK_MPI_AO_EnableChn(0, 0)); g.ao_chn = 1;
    CHECK_RK(RK_MPI_AO_SetTrackMode(0, AUDIO_TRACK_OUT_STEREO));
    CHECK_RK(RK_MPI_AO_SetVolume(0, output_volume));
    int actual_volume = -1;
    CHECK_RK(RK_MPI_AO_GetVolume(0, &actual_volume));
    if (actual_volume != output_volume) return -EIO;
    if (output_route_apply(route_mode)) return -EIO;
    attr.enSoundmode = AUDIO_SOUND_MODE_MONO;
    attr.u32PtNumPerFrm = 160; /* VQE supports 10/16 ms, not 20 ms. */
    CHECK_RK(RK_MPI_AI_SetPubAttr(0, &attr));
    CHECK_RK(RK_MPI_AI_Enable(0)); g.ai_dev = 1;
    AI_CHN_PARAM_S ai_channel = {.s32UsrFrmDepth = 4};
    CHECK_RK(RK_MPI_AI_SetChnParam(0, 0, &ai_channel));
    AI_VQE_CONFIG_S vqe = {0};
    vqe.enCfgMode = AIO_VQE_CONFIG_LOAD_FILE;
    vqe.s32WorkSampleRate = RATE;
    vqe.s32FrameSample = 160;
    vqe.s64RefChannelType = 2;
    vqe.s64RecChannelType = 1;
    vqe.s64ChannelLayoutType = 3;
    if (strlen(vqe_file) >= sizeof(vqe.aCfgFile)) return -ENAMETOOLONG;
    strcpy(vqe.aCfgFile, vqe_file);
    CHECK_RK(RK_MPI_AI_SetVqeAttr(0, 0, 0, 0, &vqe));
    CHECK_RK(RK_MPI_AI_EnableVqe(0, 0)); g.vqe = 1;
    {
        /* P0 on this board: the vendor -35 dB example reports loud in silence.
         * -10 dB with the 10 dB adaptive event path was checked against speech
         * and quiet; it is a commissioning baseline, not a classification SLA.
         * Configure before EnableChn even if listening is currently off: a
         * later STREAM listener must never hot-reconfigure the live DSP graph. */
        int ae=enable_aed();
        if(ae)fprintf(stderr,"media: AED unavailable (%d); continuing VQE/PCM, automatic detection disabled\n",ae);
    }
    CHECK_RK(RK_MPI_AI_EnableChn(0, 0)); g.ai_chn = 1;
    CHECK_RK(RK_MPI_AI_SetVolume(0, 50));
    CHECK_RK(RK_MPI_AI_SetTrackMode(0, AUDIO_TRACK_FRONT_LEFT));
    int error;
    g.decoder = opus_decoder_create(RATE, 1, &error);
    if (!g.decoder) return -ENOMEM;
    atomic_store(&g.running, 1);
    atomic_store(&g.playback_error, 0);
    error = pthread_create(&g.worker, NULL, playback_worker, NULL);
    if (error) { atomic_store(&g.running, 0); return -error; }
    g.worker_started = 1;
    pthread_mutex_lock(&hub.lock);
    memset(hub.ring,0,sizeof(hub.ring));++hub.snapshot.capture_epoch;
    hub.warm_until_ms=now_ms()+3000;
    pthread_mutex_unlock(&hub.lock);
    atomic_store(&hub.running,1);
    error=pthread_create(&hub.thread,NULL,capture_worker,NULL);
    if(error){atomic_store(&hub.running,0);return -error;}
    hub.started=1;
    return preparing?0:finish_ai_output_prepare();
}
static int start_audio(void) { return start_audio_internal(0); }

/* g.lock, current lease/business/generation already validated. Opening a
 * Source acquires lifecycle ownership, not physical devices. Sources
 * opened before acquire register at their first valid read. */
static void stream_source_register(Source *source) {
    if(source->open_lease_serial)return;
    if(g.stream_source_generation!=source->media_generation) {
        g.stream_sources=0;g.stream_source_generation=source->media_generation;
    }
    source->open_lease_serial=g.resource_serial;
    ++g.stream_sources;
}

/* g.lock; a generation change makes the old Sources ineligible even if a
 * caller has not yet released the enclosing STREAM resource lease. */
static int stream_sources_active(void) {
    return atomic_load(&g.business)==DEVICE_BUSINESS_STREAM && g.stream_sources &&
        g.stream_source_generation==device_adapter_session_generation(DEVICE_BUSINESS_STREAM);
}

int rv1106_media_listen_set(int enabled,Rv1106PcmObserver observer,void *context) {
    if(enabled && !observer)return -EINVAL;
    /* Fast cancellation does not wait for a cold ISP or a lifecycle join. */
    if(!enabled){atomic_store(&hub.enabled,0);prompt_preempt();}
    pthread_mutex_lock(&hub.observer_lock);
    hub.observer=enabled?observer:NULL;hub.observer_context=enabled?context:NULL;
    pthread_mutex_unlock(&hub.observer_lock);
    pthread_mutex_lock(&g.lock);
    while(g.transitioning)pthread_cond_wait(&g.transition_done,&g.lock);
    int rc=0;
    if(enabled) {
        atomic_store(&hub.enabled,1);
        if(g.lock_fd<0) {
            g.lock_fd=open_media_lock();
            if(g.lock_fd<0){rc=g.lock_fd;g.lock_fd=-1;goto done;}
            rc=stop_rkipc();
            if(rc) {
                /* A retained descriptor means the OEM handoff succeeded.
                 * Release it so a later listener or call checks again. */
                (void)restore_rkipc();
                close(g.lock_fd);g.lock_fd=-1;
                goto done;
            }
        }
        if(!g.sys){if(RK_MPI_SYS_Init()){rc=-EIO;goto done;}g.sys=1;}
        /* Detection is prepared before the audio channel starts. This only
         * attaches a consumer; no hot DSP reconfiguration on a live call. */
        rc=start_audio();
        if (!rc) g.vision_lock_owned = 0;
    } else if(atomic_load(&g.business)==DEVICE_BUSINESS_NONE ||
              (atomic_load(&g.business)==DEVICE_BUSINESS_STREAM && !stream_sources_active()))stop_hardware();
done:
    if(rc) {
        atomic_store(&hub.enabled,0);
        if(atomic_load(&g.business)==DEVICE_BUSINESS_NONE ||
           (atomic_load(&g.business)==DEVICE_BUSINESS_STREAM && !stream_sources_active()))stop_hardware();
    }
    pthread_mutex_unlock(&g.lock);
    if(rc)hub_update_state(RV1106_LISTEN_ERROR,rc);
    else if(!enabled)hub_update_state(RV1106_LISTEN_OFF,0);
    return rc;
}

static int start_isp(void) {
    if (g.isp_started) return 0;
    setenv("HDR_MODE", "0", 1);
    rk_aiq_static_info_t info = {0};
    if (rk_aiq_uapi2_sysctl_enumStaticMetasByPhyId(0, &info) != XCAM_RETURN_NO_ERROR) return -ENODEV;
    const char *iq = setting("LUCKFOX_IQ_DIR", "/oem/usr/share/iqfiles");
    g.isp = rk_aiq_uapi2_sysctl_init(info.sensor_info.sensor_name, iq, NULL, NULL);
    if (!g.isp) return -ENODEV;
    if (rk_aiq_uapi2_sysctl_prepare(g.isp, 0, 0, RK_AIQ_WORKING_MODE_NORMAL) != XCAM_RETURN_NO_ERROR) return -EIO;
    if (rk_aiq_uapi2_sysctl_start(g.isp) != XCAM_RETURN_NO_ERROR) return -EIO;
    g.isp_started = 1;
    /* VI rate control alone is not honored by this MIS5001 pipeline. Set the
     * actual sensor AE frame rate, as the vendor RV1106 ISP implementation does. */
    Uapi_ExpSwAttrV2_t exposure = {0};
    if (rk_aiq_user_api2_ae_getExpSwAttr(g.isp, &exposure) != XCAM_RETURN_NO_ERROR) return -EIO;
    exposure.stAuto.stFrmRate.isFpsFix = true;
    exposure.stAuto.stFrmRate.FpsValue = 15;
    if (rk_aiq_user_api2_ae_setExpSwAttr(g.isp, exposure) != XCAM_RETURN_NO_ERROR) return -EIO;
    return 0;
}

static int configure_video_rotation(void) {
    int configured = voip_encoder_rotation();
    if (configured < 0) return configured;
    unsigned business = atomic_load(&g.business);
    ROTATION_E rotation = business == DEVICE_BUSINESS_VOIP ? (ROTATION_E)configured : ROTATION_0;
    ROTATION_E actual = ROTATION_BUTT;
    CHECK_RK(RK_MPI_VENC_SetChnRotation(0, rotation));
    CHECK_RK(RK_MPI_VENC_GetChnRotation(0, &actual));
    if (actual != rotation) {
        fprintf(stderr, "media: VENC rotation readback mismatch requested=%u actual=%u\n",
                (unsigned)rotation, (unsigned)actual);
        return -EIO;
    }
    return 0;
}

static int start_video(void) {
    if (g.bound) return 0;
    /* MIS5001 supplies its full 4:3 sensor area. VI scales each axis
     * independently, so a 16:9 VOIP input stretches people horizontally.
     * Keep the existing STREAM profile; WeChat uses an undistorted 4:3
     * input which the hardware encoder rotates to 720x960. */
    unsigned width = atomic_load(&g.business) == DEVICE_BUSINESS_VOIP ? 960u : 1280u;
    const unsigned height = 720u;
    VI_DEV_ATTR_S dev = {0};
    int ret = RK_MPI_VI_GetDevAttr(0, &dev);
    if (ret == RK_ERR_VI_NOT_CONFIG) { CHECK_RK(RK_MPI_VI_SetDevAttr(0, &dev)); }
    else if (ret) return -EIO;
    CHECK_RK(RK_MPI_VI_EnableDev(0)); g.vi_dev = 1;
    VI_DEV_BIND_PIPE_S pipes = {0}; pipes.u32Num = 1; pipes.PipeId[0] = 0;
    CHECK_RK(RK_MPI_VI_SetDevBindPipe(0, &pipes));
    VI_CHN_ATTR_S channel = {0};
    channel.stSize.u32Width = width; channel.stSize.u32Height = height;
    channel.stIspOpt.u32BufCount = 3;
    channel.stIspOpt.enMemoryType = VI_V4L2_MEMORY_TYPE_DMABUF;
    channel.enPixelFormat = RK_FMT_YUV420SP;
    channel.enCompressMode = COMPRESS_MODE_NONE;
    channel.stFrameRate.s32SrcFrameRate = -1;
    channel.stFrameRate.s32DstFrameRate = 15;
    CHECK_RK(RK_MPI_VI_SetChnAttr(0, 0, &channel));
    CHECK_RK(RK_MPI_VI_EnableChn(0, 0)); g.vi_chn = 1;
    VENC_CHN_ATTR_S encoder = {0};
    encoder.stVencAttr.enType = RK_VIDEO_ID_AVC;
    encoder.stVencAttr.enPixelFormat = RK_FMT_YUV420SP;
    encoder.stVencAttr.u32MaxPicWidth = encoder.stVencAttr.u32PicWidth = encoder.stVencAttr.u32VirWidth = width;
    encoder.stVencAttr.u32MaxPicHeight = encoder.stVencAttr.u32PicHeight = encoder.stVencAttr.u32VirHeight = height;
    encoder.stVencAttr.u32StreamBufCnt = 3;
    encoder.stVencAttr.u32BufSize = width * height * 3 / 2;
    encoder.stVencAttr.u32Profile = 66;
    encoder.stRcAttr.enRcMode = VENC_RC_MODE_H264CBR;
    encoder.stRcAttr.stH264Cbr.u32Gop = 30;
    encoder.stRcAttr.stH264Cbr.u32BitRate = 1500;
    encoder.stRcAttr.stH264Cbr.fr32DstFrameRateNum = 15;
    encoder.stRcAttr.stH264Cbr.fr32DstFrameRateDen = 1;
    encoder.stRcAttr.stH264Cbr.u32SrcFrameRateNum = 15;
    encoder.stRcAttr.stH264Cbr.u32SrcFrameRateDen = 1;
    encoder.stGopAttr.enGopMode = VENC_GOPMODE_NORMALP;
    CHECK_RK(RK_MPI_VENC_CreateChn(0, &encoder)); g.venc = 1;
    /* The encoder swaps the output SPS dimensions for 90/270. A new
     * channel explicitly resets other businesses. */
    int rotation_result = configure_video_rotation();
    if (rotation_result) return rotation_result;
    VENC_H264_VUI_S vui = {0};
    CHECK_RK(RK_MPI_VENC_GetH264Vui(0, &vui));
    vui.stVuiTimeInfo.timing_info_present_flag = 1;
    vui.stVuiTimeInfo.fixed_frame_rate_flag = 1;
    vui.stVuiTimeInfo.num_units_in_tick = 1;
    vui.stVuiTimeInfo.time_scale = 30; /* H.264 progressive timing: 2 ticks/frame. */
    CHECK_RK(RK_MPI_VENC_SetH264Vui(0, &vui));
    VENC_RECV_PIC_PARAM_S receive = {.s32RecvPicNum = -1};
    CHECK_RK(RK_MPI_VENC_StartRecvFrame(0, &receive)); g.receiving = 1;
    MPP_CHN_S source = {RK_ID_VI, 0, 0}, dest = {RK_ID_VENC, 0, 0};
    CHECK_RK(RK_MPI_SYS_Bind(&source, &dest)); g.bound = 1;
    return 0;
}

/* Caller holds lock; media workers must have returned before release. */
static void stop_video_hardware(void) {
    MPP_CHN_S source = {RK_ID_VI, 0, 0}, dest = {RK_ID_VENC, 0, 0};
    if (g.bound) { RK_MPI_SYS_UnBind(&source, &dest); g.bound = 0; }
    if (g.receiving) { RK_MPI_VENC_StopRecvFrame(0); g.receiving = 0; }
    if (g.venc) { RK_MPI_VENC_DestroyChn(0); g.venc = 0; }
    if (g.vi_chn || g.vision_chn) {
        RK_MPI_VI_DisableChn(0, 0);
        g.vi_chn = g.vision_chn = 0;
    }
    if (g.vi_dev) { RK_MPI_VI_DisableDev(0); g.vi_dev = 0; }
    if (g.isp) {
        if (g.isp_started) rk_aiq_uapi2_sysctl_stop(g.isp, false);
        rk_aiq_uapi2_sysctl_deinit(g.isp); g.isp = NULL; g.isp_started = 0;
    }
}
static int start_vision_camera(void) {
    if (g.vision_chn) return 0;
    int rc = start_isp();
    if (rc) return rc;
    if (!g.sys) {
        CHECK_RK(RK_MPI_SYS_Init());
        g.sys = g.vision_sys = 1;
    }
    VI_DEV_ATTR_S dev = {0};
    rc = RK_MPI_VI_GetDevAttr(0, &dev);
    if (rc == RK_ERR_VI_NOT_CONFIG) {
        CHECK_RK(RK_MPI_VI_SetDevAttr(0, &dev));
    } else if (rc) return -EIO;
    CHECK_RK(RK_MPI_VI_EnableDev(0));
    g.vi_dev = 1;
    VI_DEV_BIND_PIPE_S pipes = {.u32Num = 1, .PipeId = {0}};
    CHECK_RK(RK_MPI_VI_SetDevBindPipe(0, &pipes));
    VI_CHN_ATTR_S channel = {0};
    channel.stSize.u32Width = VISION_CAMERA_WIDTH;
    channel.stSize.u32Height = VISION_CAMERA_HEIGHT;
    channel.stIspOpt.u32BufCount = 3;
    channel.stIspOpt.enMemoryType = VI_V4L2_MEMORY_TYPE_DMABUF;
    channel.enPixelFormat = RK_FMT_YUV420SP;
    channel.enCompressMode = COMPRESS_MODE_NONE;
    channel.u32Depth = 1;
    channel.stFrameRate.s32SrcFrameRate = -1;
    channel.stFrameRate.s32DstFrameRate = -1;
    CHECK_RK(RK_MPI_VI_SetChnAttr(0, 0, &channel));
    CHECK_RK(RK_MPI_VI_EnableChn(0, 0));
    g.vision_chn = 1;
    return 0;
}

static void stop_vision_camera(void) {
    stop_video_hardware();
    if (g.vision_sys && g.sys && !g.ai_dev && !g.ao_dev) {
        RK_MPI_SYS_Exit();
        g.sys = 0;
    }
    g.vision_sys = 0;
}

int rv1106_vision_camera_frame(uint8_t buffer[VISION_NV12_BYTES]) {
    if (pthread_mutex_trylock(&g.lock)) return -EAGAIN;
    int rc = -EBUSY;
    if (g.transitioning || atomic_load(&g.business) > DEVICE_BUSINESS_STREAM || g.vi_chn) goto done;
    if (stream_sources_active()) {
        /* An audio-only viewer will not enter the video read path. */
        if (g.vision_chn) stop_vision_camera();
        goto done;
    }
    if (g.lock_fd < 0) {
        g.lock_fd = open_media_lock();
        if (g.lock_fd < 0) { rc = g.lock_fd; g.lock_fd = -1; goto done; }
        /* Limit how long startup can defer an incoming media lease. */
        rc = stop_rkipc_with_wait(8);
        if (rc) {
            (void)restore_rkipc();
            close(g.lock_fd);
            g.lock_fd = -1;
            if (rc == -EBUSY) rc = -ETIMEDOUT;
            goto done;
        }
        g.vision_lock_owned = 1;
    }
    rc = start_vision_camera();
    if (rc) {
        stop_vision_camera();
        goto done;
    }
    VIDEO_FRAME_INFO_S info = {0};
    /* Keep the lease lock across acquire/copy/release. A call never sees a
     * borrowed VI buffer. Poll rather than delaying a high-priority lease. */
    if (RK_MPI_VI_GetChnFrame(0, 0, &info, 0)) { rc = -EAGAIN; goto done; }
    VIDEO_FRAME_S *frame = &info.stVFrame;
    size_t stride = frame->u32VirWidth;
    size_t rows = frame->u32VirHeight;
    const uint8_t *src = frame->pMbBlk ? RK_MPI_MB_Handle2VirAddr(frame->pMbBlk) : NULL;
    if (!src || frame->u32Width != VISION_CAMERA_WIDTH || frame->u32Height != VISION_CAMERA_HEIGHT ||
        frame->enPixelFormat != RK_FMT_YUV420SP || stride < VISION_CAMERA_WIDTH ||
        stride > 4096 || rows < VISION_CAMERA_HEIGHT || rows > 4096 ||
        RK_MPI_MB_GetSize(frame->pMbBlk) <
            (rows + VISION_CAMERA_HEIGHT / 2u - 1u) * stride + VISION_CAMERA_WIDTH) {
        rc = -EIO;
    } else {
        for (size_t y = 0; y < VISION_CAMERA_HEIGHT; y++)
            memcpy(buffer + y * VISION_CAMERA_WIDTH, src + y * stride, VISION_CAMERA_WIDTH);
        buffer += VISION_CAMERA_WIDTH * VISION_CAMERA_HEIGHT;
        src += rows * stride;
        for (size_t y = 0; y < VISION_CAMERA_HEIGHT / 2; y++)
            memcpy(buffer + y * VISION_CAMERA_WIDTH, src + y * stride, VISION_CAMERA_WIDTH);
        rc = 0;
    }
    if (RK_MPI_VI_ReleaseChnFrame(0, 0, &info) && !rc) rc = -EIO;
done:
    pthread_mutex_unlock(&g.lock);
    return rc;
}

void rv1106_vision_camera_close(int release_lease) {
    pthread_mutex_lock(&g.lock);
    if (release_lease) {
        while (g.transitioning) pthread_cond_wait(&g.transition_done, &g.lock);
    }
    if (!g.transitioning && g.vision_chn) stop_vision_camera();
    if (release_lease && g.vision_lock_owned) {
        int restored = restore_rkipc();
        if (restored) fprintf(stderr, "media: rkipc restore after video monitoring incomplete (%d)\n", restored);
        close(g.lock_fd);
        g.lock_fd = -1;
        g.vision_lock_owned = 0;
    }
    pthread_mutex_unlock(&g.lock);
}

static void stop_hardware(void) {
    g.transitioning=1;
    atomic_store(&g.ai_output_ready,0);
    prompt_preempt();
    atomic_store(&hub.running,0);
    pthread_mutex_lock(&hub.lock);++hub.snapshot.capture_epoch;
    pthread_cond_broadcast(&hub.ready);pthread_mutex_unlock(&hub.lock);
    atomic_store(&g.running, 0);
    pthread_mutex_lock(&g.queue_lock);
    playback_queue_reset();
    pthread_cond_broadcast(&g.queue_ready);
    pthread_mutex_unlock(&g.queue_lock);
    /* No lifecycle lock across GetFrame/SendFrame worker joins. Other callers
     * see transitioning and cannot start/close these devices under the joins. */
    pthread_mutex_unlock(&g.lock);
    if (hub.started) { pthread_join(hub.thread,NULL);hub.started=0; }
    if (g.worker_started) { pthread_join(g.worker, NULL); g.worker_started = 0; }
    pthread_mutex_lock(&g.lock);
    pthread_mutex_lock(&g.play_lock);
    playback_clock_reset(DEVICE_BUSINESS_NONE,0,g.epoch);
    pthread_mutex_unlock(&g.play_lock);
    if (g.decoder) { opus_decoder_destroy(g.decoder); g.decoder = NULL; }
    stop_video_hardware();
    if(atomic_exchange(&g.aed_enabled,0))RK_MPI_AI_DisableAed(0,0);
    if (g.vqe) { RK_MPI_AI_DisableVqe(0, 0); g.vqe = 0; }
    if (g.ai_chn) { RK_MPI_AI_DisableChn(0, 0); g.ai_chn = 0; }
    if (g.ai_dev) { RK_MPI_AI_Disable(0); g.ai_dev = 0; }
    if (g.ao_chn) { RK_MPI_AO_ClearChnBuf(0, 0); RK_MPI_AO_DisableChn(0, 0); g.ao_chn = 0; }
    if (g.ao_dev) { RK_MPI_AO_Disable(0); g.ao_dev = 0; }
    atomic_store(&g.prompt_token,0);atomic_store(&g.prompt_inflight,0);
    if (g.sys) (void)output_route_restore();
    if (g.loopback_saved) { RK_MPI_AMIX_SetControl(0, "I2STDM Digital Loopback Mode", g.old_loopback); g.loopback_saved = 0; }
    if (g.sys) { RK_MPI_SYS_Exit(); g.sys = 0; }
    g.vision_sys = 0;
    atomic_store(&hub.playback_block,0);
    g.playback_prepared_resource=g.playback_prepared_generation=0;
    g.transitioning=0;pthread_cond_broadcast(&g.transition_done);
}

int rv1106_media_prepare_playback(DeviceBusiness business,uint64_t generation) {
    if(business!=DEVICE_BUSINESS_AI || !generation)return -EINVAL;
    if(pthread_mutex_trylock(&g.lock))return -EAGAIN;
    int result=0;
    if(g.transitioning){result=-EAGAIN;goto done;}
    if(atomic_load(&g.business)!=(unsigned)business || g.lock_fd<0 ||
       generation!=device_adapter_session_generation(business)) {
        result=-ESTALE;goto done;
    }
    pthread_mutex_lock(&privacy.lock);
    int owned=privacy.business==(unsigned)business && privacy.generation==generation;
    pthread_mutex_unlock(&privacy.lock);
    if(!owned){result=-ESTALE;goto done;}
    /* A legacy source may already have completed initialization and exposed
     * playback to the protocol. Never reopen a failure/prime boundary after
     * it can have committed the leading packet. */
    if(atomic_load(&g.ai_output_ready))goto done;
    if(g.playback_prepared_resource==g.resource_serial &&
       g.playback_prepared_generation==generation)goto done;
    if(!g.sys) {
        if(RK_MPI_SYS_Init()){result=-EIO;goto failed;}
        g.sys=1;
    }
    result=start_audio_internal(1);
    if(!result && atomic_load(&g.playback_error))result=-EIO;
    if(result)goto failed;
    /* AI sink remains EAGAIN until this succeeds; a partial initialization or
     * failed zero write therefore cannot clear a prefix already committed by
     * the protocol. The silence never enters queue/clock/level telemetry. */
    result=finish_ai_output_prepare();
    if(result)goto failed;
    g.playback_prepared_resource=g.resource_serial;
    g.playback_prepared_generation=generation;
    goto done;
failed:
    /* Same exact owner is still protected by g.lock. stop_hardware marks its
     * unlocked join interval transitioning, so no new owner can be torn down
     * by cleanup of this partially initialized graph. Keep the AI lease. */
    stop_hardware();
done:
    pthread_mutex_unlock(&g.lock);return result;
}

static void prepare_call_audio(DeviceBusiness business,uint64_t generation) {
    if(business!=DEVICE_BUSINESS_VOIP || !generation)return;
    pthread_mutex_lock(&g.lock);
    if(g.transitioning || g.lock_fd<0 || atomic_load(&g.business)!=business ||
       device_adapter_session_generation(business)!=generation) {
        pthread_mutex_unlock(&g.lock);return;
    }
    /* A confirmed call can receive speech as soon as WHIP publishes its
     * handle, before the camera or video encoder has finished starting. */
    int reused=g.ai_chn && g.sys && g.ao_chn && g.decoder &&
        g.worker_started && hub.started && atomic_load(&g.running) &&
        atomic_load(&hub.running) && !atomic_load(&g.playback_error);
    int prepared=0;
    if(!reused) {
        if(g.ai_chn)stop_hardware();
        if(!g.sys) {
            prepared=RK_MPI_SYS_Init()?-EIO:0;
            if(!prepared)g.sys=1;
        }
        if(!prepared)prepared=start_audio();
        /* Clear partial hardware so the existing first read can retry. */
        if(prepared)stop_hardware();
    }
    if(prepared)fprintf(stderr,"media: WeChat audio preparation failed (%d)\n",prepared);
    pthread_mutex_unlock(&g.lock);
}

static int acquire(void *context, DeviceBusiness business) {
    (void)context;
    if (business <= DEVICE_BUSINESS_NONE || business > DEVICE_BUSINESS_ROOM) return -EINVAL;
    Rv1106PcmFrame notice={0};
    pthread_mutex_lock(&g.lock);
    int result = -EBUSY;
    if(g.transitioning)goto done;
    if (atomic_load(&g.business)) goto done;
    if (g.vision_chn) stop_vision_camera();
    result = 0;
    if (g.lock_fd < 0) {
        g.lock_fd = open_media_lock();
        if (g.lock_fd < 0) { result = g.lock_fd; g.lock_fd = -1; goto done; }
        result = stop_rkipc();
    }
    if (result) {
        stop_hardware(); restore_rkipc(); close(g.lock_fd); g.lock_fd = -1;
    } else {
        uint64_t generation=device_adapter_session_generation(business);
        ++g.resource_serial;
        g.vision_lock_owned = 0;
        g.stream_sources=0;g.stream_source_generation=0;
        atomic_store(&g.ai_output_ready,0);
        pthread_mutex_lock(&g.play_lock);
        pthread_mutex_lock(&g.queue_lock);
        /* Bind the sink to the lease before accepting its first packet. */
        g.generation=generation;playback_queue_reset();
        atomic_store(&g.business, business);
        pthread_mutex_unlock(&g.queue_lock);
        prompt_preempt();
        prompt_flush_cancelled();
        playback_clock_reset(business,generation,g.epoch);
        pthread_mutex_unlock(&g.play_lock);
        if(business>DEVICE_BUSINESS_STREAM)hub_business_boundary(1,&notice);
        privacy_reset(business,generation);
#ifdef APP_WITH_UI
        if(business==DEVICE_BUSINESS_VOIP || business==DEVICE_BUSINESS_CALL)
            app_video_reset_fitted(business,generation,
                                  business==DEVICE_BUSINESS_VOIP ? 90u : 0u,
                                  business==DEVICE_BUSINESS_VOIP ? APP_VIDEO_FIT_COVER : APP_VIDEO_FIT_CONTAIN);
        else app_video_reset(0,0);
#endif
    }
done:
    pthread_mutex_unlock(&g.lock);
    if(notice.capture_epoch)hub_notify(&notice);
    return result;
}

static void release(void *context, DeviceBusiness business) {
    (void)context;
    Rv1106PcmFrame notice={0};
    pthread_mutex_lock(&g.lock);
    while(g.transitioning)pthread_cond_wait(&g.transition_done,&g.lock);
    if (business == DEVICE_BUSINESS_NONE || atomic_load(&g.business) == business) {
        unsigned previous_business = atomic_load(&g.business);
#ifdef APP_WITH_UI
        if(previous_business==DEVICE_BUSINESS_VOIP || previous_business==DEVICE_BUSINESS_CALL)
            app_video_flush(previous_business,device_adapter_session_generation(previous_business));
#endif
        ++g.resource_serial;
        g.stream_sources=0;g.stream_source_generation=0;
        atomic_store(&g.ai_output_ready,0);
        atomic_store(&g.business, DEVICE_BUSINESS_NONE);
        prompt_preempt();
        if(previous_business>DEVICE_BUSINESS_STREAM)hub_business_boundary(0,&notice);
        privacy_reset(DEVICE_BUSINESS_NONE,0);
        if(business==DEVICE_BUSINESS_NONE)atomic_store(&hub.enabled,0);
        if(atomic_load(&hub.enabled) && g.ai_chn) {
            stop_video_hardware();
            pthread_mutex_lock(&g.play_lock);pthread_mutex_lock(&g.queue_lock);
            prompt_flush_cancelled();
            playback_queue_reset();
            if(g.ao_chn)RK_MPI_AO_ClearChnBuf(0,0);
            if(g.decoder)opus_decoder_ctl(g.decoder,OPUS_RESET_STATE);
            playback_clock_reset(DEVICE_BUSINESS_NONE,0,g.epoch);
            pthread_mutex_unlock(&g.queue_lock);pthread_mutex_unlock(&g.play_lock);
            atomic_store(&hub.playback_block,0);
        } else stop_hardware();
        /* A business transition keeps process ownership. Restarting OEM here
         * races the very next STREAM/AI/CALL acquire with its ISP and flock. */
        if (business == DEVICE_BUSINESS_NONE) {
            int restored = restore_rkipc();
            if (restored) fprintf(stderr, "media: rkipc restore incomplete (%d), run --recover-media\n", restored);
            if (g.lock_fd >= 0) { close(g.lock_fd); g.lock_fd = -1; }
            g.vision_lock_owned = 0;
        }
    }
    pthread_mutex_unlock(&g.lock);
    if(notice.capture_epoch)hub_notify(&notice);
}

static int source_open(void *context, const DeviceMediaSourceConfig *config, void **out) {
    (void)context;
    if (!config || !out) return -EINVAL;
    *out = NULL;
    int volume = playback_volume();
    if (volume < 0) return volume;
    int rotation = voip_encoder_rotation();
    if (rotation < 0) return rotation;
    int codec = audio_codec(config->audio_format);
    if (codec < 0 || config->audio_packet_ms != 20) return -ENOTSUP;
    if (!config->audio_locator || (strcmp(config->audio_locator, "rkmpi://microphone") && strcmp(config->audio_locator, "rkmpi://microphone-ai"))) return -EINVAL;
    int video = config->video_locator && *config->video_locator && config->video_format && *config->video_format && strcmp(config->video_format, "none");
    if (video && (strcmp(config->video_format, "h264") || !config->video_locator || strcmp(config->video_locator, "rkmpi://camera0"))) return -ENOTSUP;
    Source *source = calloc(1, sizeof(*source));
    if (!source) return -ENOMEM;
    source->codec = codec; source->video = video; source->business = config->business;
    source->media_generation=device_adapter_session_generation(config->business);
    source->output_rate = (!strcmp(config->audio_format, "alaw_8khz") ||
        !strcmp(config->audio_format, "g711a_8k") || !strcmp(config->audio_format, "g711a_8khz")) ? 8000 : RATE;
    if (codec == TIRTC_AUDIO_OPUS) {
        int error;
        source->encoder = opus_encoder_create(RATE, 1, OPUS_APPLICATION_VOIP, &error);
        if (!source->encoder) { free(source); return -ENOMEM; }
        opus_encoder_ctl(source->encoder, OPUS_SET_BITRATE(24000));
        opus_encoder_ctl(source->encoder, OPUS_SET_COMPLEXITY(3));
        opus_encoder_ctl(source->encoder, OPUS_SET_DTX(0));
    }
    if (video && !(source->video_data = malloc(VIDEO_MAX))) {
        if (source->encoder) opus_encoder_destroy(source->encoder);
        free(source); return -ENOMEM;
    }
    if(source->business==DEVICE_BUSINESS_STREAM) {
        int owner_result=0;
        pthread_mutex_lock(&g.lock);
        while(g.transitioning)pthread_cond_wait(&g.transition_done,&g.lock);
        /* Startup validation has no resource lease and stays unowned. A real
         * STREAM producer opens after acquire, before its peer becomes ACTIVE.
         * Recheck after transition waits; never publish a stale leased Source. */
        if(atomic_load(&g.business)==DEVICE_BUSINESS_STREAM && g.lock_fd>=0 && g.resource_serial) {
            if(source->media_generation!=device_adapter_session_generation(DEVICE_BUSINESS_STREAM))owner_result=-ECANCELED;
            else stream_source_register(source);
        }
        pthread_mutex_unlock(&g.lock);
        if(owner_result) {
            if(source->encoder)opus_encoder_destroy(source->encoder);
            free(source->video_data);free(source);return owner_result;
        }
    }
    *out = source;
    return 0;
}

static int has_video(void *context, void *handle) { (void)context; return handle && ((Source *)handle)->video; }

/* All callers hold g.lock. A yield lets interrupt/teardown enter between
 * batches without letting a resumed reader use a different business's device. */
static int capture_owner(Source *source) {
    if (atomic_load(&g.business) != source->business || g.lock_fd < 0 ||
        (source->resource_serial && source->resource_serial!=g.resource_serial)) {
        reset_capture_filter(source);return -ECANCELED;
    }
    if(source->business==DEVICE_BUSINESS_STREAM) {
        if(source->media_generation!=device_adapter_session_generation(DEVICE_BUSINESS_STREAM) ||
           (source->open_lease_serial && source->open_lease_serial!=g.resource_serial)) {
            reset_capture_filter(source);return -ECANCELED;
        }
        /* An already-opened old lease must never rebind merely because it had
         * no first capture yet. Only sources opened without a lease adopt
         * their first valid lease, and registration must happen exactly once. */
        if(!source->open_lease_serial)stream_source_register(source);
    }
    if(!source->resource_serial)source->resource_serial=g.resource_serial;
    return 0;
}

static int capture_yield(Source *source) {
    pthread_mutex_unlock(&g.lock);
    usleep(1000);
    pthread_mutex_lock(&g.lock);
    int result = capture_owner(source);
    return result ? result : g.sys ? 0 : -ECANCELED;
}

static int next_audio(void *context, void *handle, DeviceMediaPacket *packet) {
    (void)context;
    Source *source = handle;
    if (!source || !packet) return -EINVAL;
    pthread_mutex_lock(&g.lock);
    int result = -EPERM;
    if (g.transitioning || atomic_load(&g.business) != source->business || g.lock_fd < 0) goto done;
    if ((result = capture_owner(source))) goto done;
    /* A viewer can read audio first and open the shared video channel below. */
    if (g.vision_chn) stop_vision_camera();
    /* ISP and video must be ready before capture starts, avoiding an AI
     * backlog while the sensor initializes. Preflight open stays hardware-free. */
    if (source->video && (result = start_isp())) { stop_hardware(); goto done; }
    if (!g.sys) { result = RK_MPI_SYS_Init() ? -EIO : 0; if (result) { stop_hardware(); goto done; } g.sys = 1; }
    if (source->video && (result = start_video())) { stop_hardware(); goto done; }
    result = start_audio();
    if (result) { stop_hardware(); goto done; }
    uint64_t serial=g.resource_serial;
    pthread_mutex_lock(&privacy.lock);
    uint64_t resume_ns=(privacy.flags&RV1106_MUTE_MICROPHONE)?0:privacy.audio_resume_ns;
    pthread_mutex_unlock(&privacy.lock);
    pthread_mutex_unlock(&g.lock);
    int64_t deadline=now_ms()+3000;
    pthread_mutex_lock(&hub.lock);
    if(!source->audio_cursor)source->audio_cursor=hub.sequence;
    for(;;) {
        if(!atomic_load(&hub.running)){result=-ECANCELED;break;}
        if(hub.sequence>source->audio_cursor) {
            uint64_t oldest=hub.sequence>=PCM_RING_COUNT?hub.sequence-PCM_RING_COUNT+1:1;
            if(source->audio_cursor+1<oldest){source->audio_cursor=oldest-1;reset_capture_filter(source);}
            PcmSlot *slot=&hub.ring[(++source->audio_cursor)%PCM_RING_COUNT];
            if(slot->sequence!=source->audio_cursor)continue;
            if(slot->pts_ns<resume_ns)continue;
            if(now_ms()-(int64_t)(slot->pts_ns/1000000)>AUDIO_MAX_AGE_MS)continue;
            memcpy(source->pcm,slot->pcm,sizeof(source->pcm));source->audio_pts_ns=slot->pts_ns;result=1;break;
        }
        if(now_ms()>=deadline){result=-ETIMEDOUT;break;}
        struct timespec wait;clock_gettime(CLOCK_MONOTONIC,&wait);
        wait.tv_nsec+=100000000;if(wait.tv_nsec>=1000000000){++wait.tv_sec;wait.tv_nsec-=1000000000;}
        pthread_cond_timedwait(&hub.ready,&hub.lock,&wait);
    }
    pthread_mutex_unlock(&hub.lock);
    pthread_mutex_lock(&g.lock);
    if(g.transitioning || g.resource_serial!=serial || capture_owner(source)){result=-ECANCELED;goto done;}
    if(result!=1)goto done;
    pthread_mutex_lock(&privacy.lock);
    if(source->privacy_epoch!=privacy.epoch) {
        reset_capture_filter(source);if(source->encoder)opus_encoder_ctl(source->encoder,OPUS_RESET_STATE);
        source->privacy_epoch=privacy.epoch;
    }
    source->audio_privacy_epoch=privacy.audio_epoch;
    source->audio_muted=atomic_load(&hub.microphone_muted) || source->audio_pts_ns<privacy.audio_resume_ns;
    pthread_mutex_unlock(&privacy.lock);
    if(source->audio_muted){memset(source->pcm,0,sizeof(source->pcm));reset_capture_filter(source);}
    int length = SAMPLES * 2;
    if (source->codec == TIRTC_AUDIO_OPUS) length = opus_encode(source->encoder, source->pcm, SAMPLES, source->audio, sizeof(source->audio));
    else if (source->codec == TIRTC_AUDIO_ALAW) {
        if (source->output_rate == 8000) {
            int16_t reduced[SAMPLES / 2];
            length = downsample_16k_8k(source, source->pcm, SAMPLES, reduced, SAMPLES / 2);
            if (length < 0) { result = length; goto done; }
            for (int i = 0; i < length; ++i) source->audio[i] = linear_to_alaw(reduced[i]);
        } else {
            length = SAMPLES;
            for (int i = 0; i < SAMPLES; ++i) source->audio[i] = linear_to_alaw(source->pcm[i]);
        }
    } else memcpy(source->audio, source->pcm, length);
    if (length < 0) { result = -EIO; goto done; }
    *packet = (DeviceMediaPacket){source->audio, (size_t)length, 20.0, 0};
    result = 1;
done:
    pthread_mutex_unlock(&g.lock);
    return result;
}

static int contains_idr(const unsigned char *data, size_t size) {
    for (size_t i = 0; i + 4 < size; ++i) {
        if (data[i] || data[i + 1]) continue;
        size_t nal = data[i + 2] == 1 ? i + 3 : (data[i + 2] == 0 && data[i + 3] == 1 ? i + 4 : 0);
        if (nal && nal < size && (data[nal] & 31) == 5) return 1;
    }
    return 0;
}

static int next_video(void *context, void *handle, int force_key, DeviceMediaPacket *packet) {
    (void)context;
    Source *source = handle;
    if (!source || !packet || !source->video) return -EINVAL;
    pthread_mutex_lock(&g.lock);
    int result = -EPERM;
    if (g.transitioning || atomic_load(&g.business) != source->business || g.lock_fd < 0) goto done;
    if ((result = capture_owner(source))) goto done;
    if (g.vision_chn) stop_vision_camera();
    if ((result = start_isp())) { if(source->business==DEVICE_BUSINESS_AI)stop_video_hardware();else stop_hardware(); goto done; }
    if (!g.sys) { result = RK_MPI_SYS_Init() ? -EIO : 0; if (result) { if(source->business==DEVICE_BUSINESS_AI)stop_video_hardware();else stop_hardware(); goto done; } g.sys = 1; }
    result = start_video();
    if (result) { if(source->business==DEVICE_BUSINESS_AI)stop_video_hardware();else stop_hardware(); goto done; }
    pthread_mutex_lock(&privacy.lock);
    uint64_t camera_epoch=privacy.camera_epoch;
    int camera_muted=!!(privacy.flags&RV1106_MUTE_CAMERA);
    uint64_t resume_ns=privacy.camera_resume_ns;
    int changed=source->video_privacy_epoch!=camera_epoch;
    pthread_mutex_unlock(&privacy.lock);
    if(changed && !camera_muted)force_key=1;
    if (force_key && RK_MPI_VENC_RequestIDR(0, RK_FALSE)) { result = -EIO; goto done; }
    int64_t deadline = now_ms() + 500;
    int64_t resync_started = -1;
    unsigned drained = 0, drained_bytes = 0;
    int fresh_idr_requested = 0;
    if(changed && !camera_muted){resync_started=now_ms();deadline=resync_started+RESYNC_DEADLINE_MS;fresh_idr_requested=1;}
    for (;;) {
        if (now_ms() >= deadline || drained >= RESYNC_FRAME_MAX || drained_bytes >= RESYNC_BYTES_MAX) {
            result = -ETIMEDOUT; goto done;
        }
        VENC_PACK_S packs[16] = {0};
        VENC_STREAM_S stream = {.pstPack = packs, .u32PackCount = 16};
        if (RK_MPI_VENC_GetStream(0, &stream, resync_started >= 0 ? 20 : 100)) {
            if (resync_started >= 0 && (result = capture_yield(source))) goto done;
            continue;
        }
        size_t length = 0;
        int stale = 0, key = 0, request_idr = 0;
        result = -EOVERFLOW;
        if (!stream.u32PackCount || stream.u32PackCount > 16) goto release_stream;
        stale = now_ms() - (int64_t)(packs[0].u64PTS / 1000) > VIDEO_MAX_AGE_MS ||
            (!camera_muted && packs[0].u64PTS*UINT64_C(1000)<resume_ns);
        for (unsigned i = 0; i < stream.u32PackCount; ++i) {
            VENC_PACK_S *p = &packs[i];
            if (p->u32Len > VIDEO_MAX - length) goto release_stream;
            if (!stale) {
                /* On RV1106 the MB maps the payload start; u32Offset is ring
                 * bookkeeping. Never add it to Handle2VirAddr again. */
                void *data = RK_MPI_MB_Handle2VirAddr(p->pMbBlk);
                if (!data) { result = -EIO; goto release_stream; }
                memcpy(source->video_data + length, data, p->u32Len);
            }
            length += p->u32Len;
        }
        if (!length) { result = -EIO; goto release_stream; }
        if (stale) {
            if (resync_started < 0) {
                resync_started = now_ms(); deadline = resync_started + RESYNC_DEADLINE_MS;
            }
            result = 0; /* Internal retry only: never return EOF for live capture. */
        } else {
            key = contains_idr(source->video_data, length);
            if (resync_started >= 0 && !key) {
                if (!fresh_idr_requested) { fresh_idr_requested = 1; request_idr = 1; }
                result = 0;
            } else {
                source->video_privacy_epoch=camera_epoch;
                *packet = (DeviceMediaPacket){source->video_data, length, 1000.0 / 15, key};
                result = 1;
            }
        }
release_stream:
        RK_MPI_VENC_ReleaseStream(0, &stream);
        if (result) {
            goto done;
        }
        ++drained; drained_bytes += length;
        /* Request only once after reaching current data. Requesting while an
         * old encoded ring is full can merely return another stale IDR. */
        if (request_idr && RK_MPI_VENC_RequestIDR(0, RK_FALSE)) { result = -EIO; goto done; }
        if (!(drained % 16) && (result = capture_yield(source))) goto done;
    }
done:
    pthread_mutex_unlock(&g.lock);
    return result;
}

static void source_close(void *context, void *handle) {
    (void)context;
    Source *source = handle;
    if (!source) return;
    pthread_mutex_lock(&g.lock);
    while(g.transitioning)pthread_cond_wait(&g.transition_done,&g.lock);
    /* The core stops further reads before this callback; its handoff waits
     * for producer exit. Another Source may still read the same devices, so
     * only the last current owner may power them down. Unleased preflight
     * Sources and late closes from an older session cannot touch a new owner. */
    if(source->business==DEVICE_BUSINESS_STREAM && source->open_lease_serial &&
       source->open_lease_serial==g.resource_serial &&
       atomic_load(&g.business)==DEVICE_BUSINESS_STREAM && g.lock_fd>=0 &&
       source->media_generation==g.stream_source_generation &&
       source->media_generation==device_adapter_session_generation(DEVICE_BUSINESS_STREAM) &&
       g.stream_sources) {
        if(!--g.stream_sources) {
            if(atomic_load(&hub.enabled))stop_video_hardware();
            else stop_hardware();
        }
    }
    if(source->video && source->business==DEVICE_BUSINESS_AI && source->resource_serial &&
       source->resource_serial==g.resource_serial && atomic_load(&g.business)==DEVICE_BUSINESS_AI)
        stop_video_hardware();
    pthread_mutex_unlock(&g.lock);
    if (source->encoder) opus_encoder_destroy(source->encoder);
    free(source->video_data); free(source);
}

static int sink_enabled(void *context, DeviceBusiness business, int video) {
    (void)context; (void)video;
    return business > DEVICE_BUSINESS_NONE && business <= DEVICE_BUSINESS_ROOM;
}

static int privacy_begin(void *context,DeviceMediaSource *media,int video,DeviceMediaPacket *packet) {
    (void)context;
    pthread_mutex_lock(&privacy.lock);
    if(!media || media->ops.context!=&g)return 1;
    Source *source=media->handle;
    if(!source || source->business!=privacy.business || source->media_generation!=privacy.generation)return 0;
    if(video) {
        if(privacy.flags&RV1106_MUTE_CAMERA) {
            if(source->business==DEVICE_BUSINESS_VOIP) {
                int rotate=voip_encoder_rotation();
                if(rotate==ROTATION_90||rotate==ROTATION_270){packet->data=black_720x960;packet->length=sizeof(black_720x960);}
                else{packet->data=black_960x720;packet->length=sizeof(black_960x720);}
            } else{packet->data=black_1280x720;packet->length=sizeof(black_1280x720);}
            packet->key_frame=1;
        } else if(source->video_privacy_epoch!=privacy.camera_epoch)return 0;
    } else if(!(privacy.flags&RV1106_MUTE_MICROPHONE) &&
              (source->audio_privacy_epoch!=privacy.audio_epoch || source->audio_pts_ns<privacy.audio_resume_ns))return 0;
    else if((privacy.flags&RV1106_MUTE_MICROPHONE) && !source->audio_muted) {
        memset(source->pcm,0,sizeof(source->pcm));reset_capture_filter(source);
        int length=SAMPLES*2;
        if(source->codec==TIRTC_AUDIO_OPUS) {
            opus_encoder_ctl(source->encoder,OPUS_RESET_STATE);
            length=opus_encode(source->encoder,source->pcm,SAMPLES,source->audio,sizeof(source->audio));
        } else if(source->codec==TIRTC_AUDIO_ALAW) {
            length=source->output_rate==8000?SAMPLES/2:SAMPLES;
            memset(source->audio,linear_to_alaw(0),(size_t)length);
        } else memset(source->audio,0,(size_t)length);
        if(length<=0)return 0;
        source->audio_muted=1;packet->data=source->audio;packet->length=(size_t)length;
    }
    return 1;
}
static void privacy_end(void *context){(void)context;pthread_mutex_unlock(&privacy.lock);}

static int sink_submit(void *context, const DeviceDownlinkFrame *frame) {
    (void)context;
    if (!frame || !frame->data || !frame->length) return -EINVAL;
    if (atomic_load(&g.business) != frame->business) return -ECANCELED;
    if (frame->video) {
#ifdef APP_WITH_UI
        if(frame->media!=TIRTC_VIDEO_JPEG) return -ENOTSUP;
        return app_video_submit(frame->business,frame->generation,frame->timestamp_ms,frame->data,frame->length);
#else
        return 0;
#endif
    }
    /* Prefix ownership stays with the protocol until this AI graph has fully
     * initialized/primed. A preparing failure or unlocked teardown join must
     * never accept then clear the first packet. Other businesses retain their
     * existing early bounded-queue behavior. Check before an old AO error. */
    if(frame->business==DEVICE_BUSINESS_AI && !atomic_load(&g.ai_output_ready))return -EAGAIN;
    if (atomic_load(&g.playback_error)) return -EIO;
    int alaw8 = frame->media == TIRTC_AUDIO_ALAW && frame->flags == TIRTC_AUDIOSAMPLE_8K16B1C;
    if (!alaw8 && frame->flags != TIRTC_AUDIOSAMPLE_16K16B1C) return -ENOTSUP;
    if (frame->length > PAYLOAD_MAX) return -EMSGSIZE;
    unsigned packet_samples;
    if (frame->media == TIRTC_AUDIO_PCM) {
        if (frame->length > 3840 || (frame->length & 1)) return -EINVAL;
        packet_samples = frame->length / 2;
    } else if (frame->media == TIRTC_AUDIO_ALAW) {
        if (frame->length > (alaw8 ? 960u : 1920u)) return -EINVAL;
        packet_samples = frame->length * (alaw8 ? 2 : 1);
    }
    else if (frame->media == TIRTC_AUDIO_OPUS) {
        int samples = opus_packet_get_nb_samples(frame->data, frame->length, RATE);
        if (samples <= 0 || samples > 1920) return -EINVAL;
        packet_samples = samples;
    } else return -ENOTSUP;
    if (pthread_mutex_trylock(&g.queue_lock)) return -EAGAIN;
    int result = 0;
    /* Release may have completed between the first check and trylock. */
    if (atomic_load(&g.business) != frame->business) result = -ECANCELED;
    else if(frame->business==DEVICE_BUSINESS_AI && !atomic_load(&g.ai_output_ready))result=-EAGAIN;
    else if (g.generation && frame->generation != g.generation) result = -ESTALE;
    else if (frame->business != DEVICE_BUSINESS_AI &&
             xiaotai_media_expired((uint32_t)now_ms(), frame->received_ms, XIAOTAI_LIVE_RX_MS)) result = -ETIME;
    if(!result && atomic_load(&g.prompt_token)) {
        prompt_preempt();
        /* Keep any RTC packets already accepted during cancellation. */
        unsigned kept=0,samples=0;
        for(unsigned i=0;i<g.count;++i) {
            AudioItem *queued=&g.queue[(g.head+i)%QUEUE_COUNT];
            if(!queued->prompt_token) {
                if(kept!=i)g.queue[(g.head+kept)%QUEUE_COUNT]=*queued;
                samples+=queued->samples;++kept;
            }
        }
        g.count=kept;g.queued_samples=samples;
    }
    if (!result) result = playback_admit(frame->business, packet_samples);
    if (!result) {
        /* Accepted downlink is the playback boundary, even before AO starts. */
        if(!atomic_exchange(&hub.playback_block,1))atomic_fetch_add(&hub.playback_started,1);
        g.generation = frame->generation;
        AudioItem *item = &g.queue[(g.head + g.count) % QUEUE_COUNT];
        item->length = frame->length; item->media = frame->media; item->flags = frame->flags; item->epoch = g.epoch;
        item->timestamp_ms=frame->timestamp_ms; item->generation=frame->generation;
        item->prompt_token=0; item->received_ms=frame->received_ms; item->business=frame->business;
        item->samples = packet_samples;
        memcpy(item->data, frame->data, frame->length);
        ++g.count;
        g.queued_samples += packet_samples;
        pthread_cond_signal(&g.queue_ready);
    }
    pthread_mutex_unlock(&g.queue_lock);
    return result;
}

static void sink_flush(void *context, DeviceBusiness business, uint64_t generation) {
    (void)context;
#ifdef APP_WITH_UI
    if(business==DEVICE_BUSINESS_VOIP || business==DEVICE_BUSINESS_CALL)
        app_video_flush(business,generation);
#endif
    pthread_mutex_lock(&g.lock);
    if (atomic_load(&g.business) != business) { pthread_mutex_unlock(&g.lock); return; }
    pthread_mutex_lock(&g.play_lock);
    pthread_mutex_lock(&g.queue_lock);
    if (!g.generation || !generation || generation == g.generation) {
        playback_queue_reset();
        playback_clock_reset(business,g.generation,g.epoch);
        if (g.decoder) opus_decoder_ctl(g.decoder, OPUS_RESET_STATE);
        if (g.ao_chn) RK_MPI_AO_ClearChnBuf(0, 0);
    }
    pthread_mutex_unlock(&g.queue_lock);
    pthread_mutex_unlock(&g.play_lock);
    pthread_mutex_unlock(&g.lock);
}

int rv1106_media_install(DeviceAdapterV1 *adapter) {
    if (!adapter) return -EINVAL;
    int route_mode=output_route_mode();
    if (route_mode<0) return route_mode;
    int volume = playback_volume();
    if (volume < 0) return volume;
    int rotation = voip_encoder_rotation();
    if (rotation < 0) return rotation;
    pthread_once(&hub_once,hub_initialize);
    DeviceMediaPrivacyOps privacy_ops={&g,privacy_begin,privacy_end};
    extern int device_media_privacy_install(const DeviceMediaPrivacyOps *) __attribute__((weak));
    int privacy_result=device_media_privacy_install?device_media_privacy_install(&privacy_ops):0;
    if(privacy_result && privacy_result!=-EALREADY)return privacy_result;
    adapter->media_source = (DeviceMediaSourceOps){&g, source_open, has_video, next_audio, next_video, source_close};
    adapter->media_sink = (DeviceMediaSinkOps){&g, sink_enabled, sink_submit, sink_flush};
    int round_result=device_media_set_ai_playback_handlers(playback_ai_round, playback_ai_drained);
    if(round_result)return round_result;
    int prepare_result=device_resource_set_call_audio_preparer(prepare_call_audio);
    if(prepare_result)return prepare_result;
    adapter->resource = (DeviceResourceOps){&g, acquire, release};
    return 0;
}

void rv1106_media_shutdown(void) { release(&g, DEVICE_BUSINESS_NONE); }
