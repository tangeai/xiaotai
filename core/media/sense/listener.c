// SPDX-License-Identifier: MIT
#include "capture.h"
#include "speech.h"
#include "wake.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/worker.h"
#include <errno.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

typedef struct { xt_listener_config_t cfg; uint32_t id; } Change;
typedef struct { uint32_t generation,token; uint8_t *data; size_t bytes; } Prompt;
typedef struct { SensePcmFrame f; uint32_t generation,sequence; } Observation;
static struct {
    xt_worker_t *worker;
    xiaotai_mutex_t mutex;
    xiaotai_queue_t config,frames,clips,prompts;
    xiaotai_signal_t signal;
    atomic_uint wanted,requested,applied,silence;
    atomic_uint ticket[REC_BUFFER_COUNT];
    atomic_bool quit;
    uint32_t next, published;
    xt_listener_config_t cfg;
    xt_listener_status_t current,view;
    RecCapture capture;
    Prompt prompt;
    RecSpeechAudio audio;
    size_t cursor;
    bool tail,paused;
} listener;
static void free_prompt(Prompt *p)
{
    if (p->data) { rec_erase(p->data,p->bytes); xiaotai_mem_free(p->data); }
    *p=(Prompt){0};
}
static void finish_prompt(bool cancel)
{
    if (cancel && listener.prompt.data) xt_stream_interrupt(listener.prompt.generation);
    free_prompt(&listener.prompt);
    listener.audio=(RecSpeechAudio){0};
    listener.current.speaking=false;
    listener.tail=false;
    listener.cursor=0;
}
static bool valid_prompt(const Prompt *p)
{
    return p->generation==listener.cfg.generation && p->generation==atomic_load(&listener.wanted) &&
        p->token==atomic_load(&listener.silence);
}
static void speak(void)
{
    Prompt *p=&listener.prompt;
    if (p->data && !valid_prompt(p)) finish_prompt(true);
    if (!p->data && xiaotai_queue_receive(&listener.prompts,p,0)) {
        int rc=!valid_prompt(p)?-ESTALE:listener.capture.event_active?-EBUSY:
            rec_speech_wav_parse(p->data,p->bytes,&listener.audio);
        listener.current.speech_error=rc;
        if (rc) { finish_prompt(false); return; }
        listener.current.speaking=true;
        xt_stream_round_begin(p->generation);
        xt_wake_suspend();
        rec_capture_abort(&listener.capture,XT_CAPTURE_SUSPENDED,"正在播放语音",1);
        listener.paused=true;
    }
    if (!p->data) return;
    if (listener.tail) {
        if (xt_stream_drained(p->generation)) finish_prompt(false);
        return;
    }
    /* Bounded batches leave room to service invalidation and the mic. */
    for (unsigned i=0;i<4 && valid_prompt(p);++i) {
        int16_t pcm[SENSE_PCM_SAMPLES];
        size_t n=rec_speech_pcm(&listener.audio,listener.cursor,pcm,SENSE_PCM_SAMPLES);
        if (!n) {
            xt_stream_round_end(p->generation);
            listener.tail=true;
            break;
        }
        int rc=xt_stream_prompt(p->generation,pcm,n);
        rec_erase(pcm,sizeof(pcm));
        if (rc==-EAGAIN) break;
        if (rc) { listener.current.speech_error=rc; finish_prompt(true); break; }
        listener.cursor+=n;
    }
}
static void recycle(void)
{
    RecCapture *c=&listener.capture;
    for (unsigned i=0;i<REC_BUFFER_COUNT;++i) {
        RecSegment *s=&c->buffers[i];
        if (s->state==REC_ERASING || (s->state==REC_SENDING && !atomic_load(&listener.ticket[i])))
            rec_capture_release(c,s);
    }
}
static void collect(void)
{
    RecCapture *c=&listener.capture;
    if (!c->enabled || listener.cfg.generation!=atomic_load(&listener.wanted)) return;
    rec_capture_pump(c);
    RecSegment *s=rec_capture_take(c);
    if (!s) return;
    unsigned i=(unsigned)(s-c->buffers);
    if (!++listener.next) ++listener.next;
    xt_clip_t clip={.generation=listener.cfg.generation,.slot=i,.ticket=listener.next,
        .pcm=s->pcm,.samples=s->samples,.revision=s->config_revision,.index=s->segment_index,
        .first=s->sample_start,.last=s->sample_end};
    memcpy(clip.request,s->request_id,sizeof(clip.request));
    memcpy(clip.event,s->event_id,sizeof(clip.event));
    atomic_store(&listener.ticket[i],clip.ticket);
    if (!xiaotai_queue_send(&listener.clips,&clip,0)) {
        atomic_store(&listener.ticket[i],0);
        s->state=REC_SEALED;
    }
}
static void configure(const Change *q)
{
    RecCapture *c=&listener.capture;
    const xt_listener_config_t *cfg=&q->cfg;
    bool reset=listener.cfg.generation!=cfg->generation;
    if (reset) {
        finish_prompt(true);
        rec_capture_enable(c,false,NULL);
        xt_wake_configure(0,&listener.current.wake);
        listener.paused=false;
        listener.current=(xt_listener_status_t){.generation=cfg->generation};
    }
    if (cfg->capture) {
        rec_capture_configure(c,cfg->cap_samples,cfg->revision);
        (void)rec_capture_set_cooldown(c,cfg->cooldown);
    }
    rec_capture_enable(c,cfg->generation && cfg->capture,NULL);
    if (reset || listener.cfg.sensitivity!=cfg->sensitivity)
        xt_wake_configure(cfg->sensitivity,&listener.current.wake);
    listener.cfg=*cfg;
    atomic_store(&listener.applied,q->id);
}
static void consume(Observation *o)
{
    if (!o->generation || o->generation!=listener.cfg.generation ||
        o->generation!=atomic_load(&listener.wanted)) return;
    RecCapture *c=&listener.capture;
    SensePcmFrame *f=&o->f;
    if (f->state==SENSE_LISTEN_PLAYBACK || listener.prompt.data) {
        if (!listener.paused) {
            rec_capture_abort(c,XT_CAPTURE_SUSPENDED,"设备正在播放，识别已暂停",1);
            xt_wake_suspend();
            listener.current.wake.warmed=false;
        }
        listener.paused=true;
    } else {
        listener.paused=false;
        double total=0;
        for (unsigned i=0;i<SENSE_PCM_SAMPLES;++i) total+=(double)f->pcm[i]*f->pcm[i];
        f->rms_dbfs=total>0 ? (float)(10*log10(total/(SENSE_PCM_SAMPLES*1073741824.0))) : -120.f;
        if (listener.cfg.sensitivity) xt_wake_feed(f,&listener.current.wake);
        if (c->enabled) {
            f->activity=f->aed_error?SENSE_ACTIVITY_UNKNOWN:
                (f->aed_event || f->aed_loud)?SENSE_ACTIVITY_SOUND:SENSE_ACTIVITY_QUIET;
            if (f->aed_error) {
                if (c->have_sequence || c->state!=XT_CAPTURE_ERROR)
                    rec_capture_abort(c,XT_CAPTURE_ERROR,"声音检测器不可用",1);
                c->last=*f;
            } else rec_capture_feed(c,f,true);
        }
    }
    listener.current.sequence=o->sequence;
}
static void publish(void)
{
    rec_capture_snapshot(&listener.capture,&listener.current);
    if (xiaotai_mutex_lock(&listener.mutex,XIAOTAI_WAIT_FOREVER)) {
        listener.view=listener.current;
        listener.published=atomic_load(&listener.applied);
        xiaotai_mutex_unlock(&listener.mutex);
    }
}
static void run(void *arg)
{
    (void)arg;
    while (!atomic_load(&listener.quit)) {
        (void)xiaotai_signal_take(&listener.signal,listener.prompt.data?8:100);
        Change q;
        if (xiaotai_queue_receive(&listener.config,&q,0)) configure(&q);
        recycle();
        speak();
        Observation frame;
        for (unsigned i=0;i<16 && xiaotai_queue_receive(&listener.frames,&frame,0);++i) {
            consume(&frame);
            rec_erase(&frame,sizeof(frame));
            recycle();
            collect();
        }
        publish();
    }
    finish_prompt(true);
    xt_wake_configure(0,&listener.current.wake);
}
int xt_listener_init(void)
{
    if (listener.worker) return -EALREADY;
    char prefix[17];
    snprintf(prefix,sizeof(prefix),"%016llx",(unsigned long long)xiaotai_time_us());
    int rc=rec_capture_init(&listener.capture,prefix);
    if (rc) return rc;
    if ((rc=xiaotai_mutex_init(&listener.mutex))) goto capture;
    if ((rc=xiaotai_signal_init(&listener.signal))) goto mutex;
    if ((rc=xiaotai_queue_init(&listener.config,1,sizeof(Change),XIAOTAI_MEM_BULK))) goto signal;
    if ((rc=xiaotai_queue_init(&listener.frames,16,sizeof(Observation),XIAOTAI_MEM_BULK))) goto config;
    if ((rc=xiaotai_queue_init(&listener.clips,REC_BUFFER_COUNT,sizeof(xt_clip_t),XIAOTAI_MEM_BULK))) goto frames;
    if ((rc=xiaotai_queue_init(&listener.prompts,1,sizeof(Prompt),XIAOTAI_MEM_BULK))) goto clips;
    atomic_store(&listener.quit,false);
    rc=xt_worker_start(&listener.worker,run,NULL,512*1024,XT_WORKER_HIGHEST);
    if (!rc) return 0;
    xiaotai_queue_deinit(&listener.prompts);
clips: xiaotai_queue_deinit(&listener.clips);
frames: xiaotai_queue_deinit(&listener.frames);
config: xiaotai_queue_deinit(&listener.config);
signal: xiaotai_signal_deinit(&listener.signal);
mutex: xiaotai_mutex_deinit(&listener.mutex);
capture: rec_capture_destroy(&listener.capture);
    return rc;
}
void xt_listener_shutdown(void)
{
    if (!listener.worker) return;
    atomic_store(&listener.quit,true);
    xiaotai_signal_give(&listener.signal);
    xt_worker_join(&listener.worker);
    Prompt p;
    if (xiaotai_queue_receive(&listener.prompts,&p,0)) free_prompt(&p);
    xiaotai_queue_deinit(&listener.prompts);
    xiaotai_queue_deinit(&listener.clips);
    xiaotai_queue_deinit(&listener.frames);
    xiaotai_queue_deinit(&listener.config);
    xiaotai_signal_deinit(&listener.signal);
    xiaotai_mutex_deinit(&listener.mutex);
    rec_capture_destroy(&listener.capture);
    memset(&listener,0,sizeof(listener));
}
int xt_listener_configure(const xt_listener_config_t *cfg)
{
    if (!cfg || !listener.worker || cfg->sensitivity>3 ||
        ((!cfg->generation) && (cfg->capture || cfg->sensitivity)) ||
        (cfg->capture && (!cfg->revision || cfg->cap_samples<2*REC_RATE || cfg->cap_samples>REC_CAP_MAX ||
         (cfg->cooldown!=30 && cfg->cooldown!=60 && cfg->cooldown!=120)))) return -EINVAL;
    uint32_t id=atomic_fetch_add(&listener.requested,1)+1;
    atomic_store(&listener.wanted,cfg->generation);
    Change change={.cfg=*cfg,.id=id};
    xiaotai_queue_overwrite(&listener.config,&change);
    xiaotai_signal_give(&listener.signal);
    return 0;
}
bool xt_listener_idle(void)
{
    return !atomic_load(&listener.wanted) && atomic_load(&listener.requested)==atomic_load(&listener.applied);
}
void xt_listener_observe(const xt_pcm_observation_t *o)
{
    if (!o || !o->pcm || !o->generation || o->generation!=atomic_load(&listener.wanted)) return;
    Observation frame={.generation=o->generation,.sequence=o->sequence,
        .f={.capture_epoch=o->generation,.sample_count=SENSE_PCM_SAMPLES,
            .sample_start=(uint64_t)o->sequence*SENSE_PCM_SAMPLES,.monotonic_ns=o->pts_us*1000,
            .aed_db=o->db,.aed_event=o->event,.aed_loud=o->loud,.aed_error=o->event_error,
            .state=o->playing?SENSE_LISTEN_PLAYBACK:SENSE_LISTEN_READY}};
    memcpy(frame.f.pcm,o->pcm,sizeof(frame.f.pcm));
    (void)xiaotai_queue_send(&listener.frames,&frame,0);
    xiaotai_signal_give(&listener.signal);
}
bool xt_listener_take(xt_clip_t *clip)
{
    return clip && listener.worker && xiaotai_queue_receive(&listener.clips,clip,0);
}
void xt_listener_release(xt_clip_t *clip)
{
    if (!clip || !listener.worker || !clip->ticket || clip->slot>=REC_BUFFER_COUNT) return;
    uint32_t old=clip->ticket;
    if (atomic_compare_exchange_strong(&listener.ticket[clip->slot],&old,0))
        xiaotai_signal_give(&listener.signal);
    *clip=(xt_clip_t){0};
}
bool xt_listener_read(uint32_t g,xt_listener_status_t *out)
{
    if (!out || !g || g!=atomic_load(&listener.wanted) || !xiaotai_mutex_lock(&listener.mutex,0)) return false;
    /* A worker may have applied a new sensitivity or consent revision after
     * it published the old copy. Never hand that previous view to the owner. */
    bool match=listener.view.generation==g && listener.published==atomic_load(&listener.requested);
    if (match) *out=listener.view;
    xiaotai_mutex_unlock(&listener.mutex);
    return match;
}
void xt_listener_silence(void)
{
    if (!listener.worker) return;
    ++listener.silence;
    xiaotai_signal_give(&listener.signal);
}
int xt_listener_speak(uint32_t g,uint8_t *data,size_t bytes)
{
    if (!g || !data || !bytes || bytes>REC_SPEECH_WAV_MAX || !listener.worker) return -EINVAL;
    if (g!=atomic_load(&listener.wanted)) return -ESTALE;
    Prompt p={.generation=g,.data=data,.bytes=bytes,.token=atomic_load(&listener.silence)};
    if (!xiaotai_queue_send(&listener.prompts,&p,0)) return -EBUSY;
    xiaotai_signal_give(&listener.signal);
    return 0;
}
