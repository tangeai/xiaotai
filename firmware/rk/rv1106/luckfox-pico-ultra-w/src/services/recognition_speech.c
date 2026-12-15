/* SPDX-License-Identifier: MIT
 * Finite application speech worker. UI only changes gates and queues work.
 * Speech is never a reason to acquire microphone/camera resources. */
#include "app_recognition_speech.h"
#include "recognition_speech_internal.h"
#include "rv1106_media.h"
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define SPEECH_QUEUE 8u
#define SPEECH_SEEN 64u
typedef struct {
    char request_id[65],item_id[65];
    uint64_t revision,created_ms;
    unsigned epoch;
} SpeechJob;
typedef struct { char request_id[65],item_id[65];uint64_t revision; } SpeechSeen;
static struct {
    pthread_mutex_t lock;
    pthread_cond_t wake,idle;
    pthread_t thread;
    int initialized,runtime,monitor,voice,visible,busy,playing,business;
    atomic_bool stopping,allowed;
    atomic_uint epoch;
    uint64_t token,gate_since_ms,revision,latest_created_ms,latest_revision;
    RecCredentials credentials;
    char latest_request[65],error[192];
    SpeechJob latest[SPEECH_QUEUE],queue[SPEECH_QUEUE];
    unsigned latest_count,head,count,seen_next;
    SpeechSeen seen[SPEECH_SEEN];
} speech={.lock=PTHREAD_MUTEX_INITIALIZER,.wake=PTHREAD_COND_INITIALIZER,.idle=PTHREAD_COND_INITIALIZER};

static int current(unsigned epoch) {
    return !atomic_load(&speech.stopping)&&atomic_load(&speech.allowed)&&atomic_load(&speech.epoch)==epoch;
}
static uint64_t cancel_locked(void) {
    atomic_fetch_add(&speech.epoch,1u);
    rec_erase(speech.queue,sizeof(speech.queue));speech.head=speech.count=0;
    ++speech.revision;return speech.token;
}
static uint64_t gate_locked(void) {
    int before=atomic_load(&speech.allowed);
    int allow=speech.runtime&&speech.monitor&&speech.voice&&speech.visible&&!speech.business&&!atomic_load(&speech.stopping);
    atomic_store(&speech.allowed,allow);
    if(allow&&!before)speech.gate_since_ms=rec_millis();
    return !allow?cancel_locked():0;
}
static int seen_locked(const SpeechJob *job) {
    for(unsigned i=0;i<SPEECH_SEEN;++i)if(!strcmp(speech.seen[i].request_id,job->request_id)&&
        !strcmp(speech.seen[i].item_id,job->item_id)) {
        if(job->revision>speech.seen[i].revision)speech.seen[i].revision=job->revision;
        return 1;
    }
    SpeechSeen *slot=&speech.seen[speech.seen_next++%SPEECH_SEEN];
    snprintf(slot->request_id,sizeof(slot->request_id),"%s",job->request_id);
    snprintf(slot->item_id,sizeof(slot->item_id),"%s",job->item_id);slot->revision=job->revision;
    return 0;
}
static int queue_locked(const SpeechJob *job) {
    if(speech.count==SPEECH_QUEUE)return -ENOSPC;
    SpeechJob *slot=&speech.queue[(speech.head+speech.count++)%SPEECH_QUEUE];
    *slot=*job;slot->epoch=atomic_load(&speech.epoch);
    pthread_cond_signal(&speech.wake);return 0;
}
static const char *error_text(int result) {
    switch(result) {
        case -E2BIG:return "语音内容过长，暂时无法播报";
        case -ENOTSUP:return "暂不支持此语音格式";
        case -EPROTO:return "语音内容暂时不可用";
        case -EACCES:return "语音获取失败，请稍后重试";
        case -ENOENT:return "语音尚未就绪";
        case -EBUSY:return "设备正在通话，已跳过播报";
        case -EAGAIN:return "设备正在播放，已跳过播报";
        case -ETIMEDOUT:return "语音播放超时";
        default:return "语音播报未完成，可稍后重试";
    }
}
static int play_audio(const SpeechJob *job,const RecSpeechAudio *audio) {
    if(!current(job->epoch))return -ECANCELED;
    uint64_t capture_started=rec_millis(),until=capture_started+30000u;int result;
    for(;;) {
        if(!current(job->epoch)){result=-ECANCELED;break;}
        result=app_recognition_speech_reserve_capture();
        if(result!=-EAGAIN)break;
        if(rec_millis()>=until){result=-ETIMEDOUT;break;}
        struct timespec delay={.tv_nsec=10000000L};nanosleep(&delay,NULL);
    }
    if(result)return result;
    if(!current(job->epoch)){app_recognition_speech_release_capture();return -ECANCELED;}
    uint64_t token=0,begin_started=rec_millis(),begin_deadline=begin_started+500u;
    for(;;) {
        if(!current(job->epoch)){result=-ECANCELED;break;}
        if(rec_millis()>=begin_deadline){result=-EAGAIN;break;}
        result=rv1106_media_prompt_begin(&token);
        /* Ordinary STREAM capture briefly owns the lifecycle/play locks.
         * Retry only that contention, never a real high-priority busy owner. */
        if(result!=-EAGAIN)break;
        uint64_t now=rec_millis();if(now>=begin_deadline)break;
        uint64_t pause_ms=begin_deadline-now;if(pause_ms>10u)pause_ms=10u;
        struct timespec pause={.tv_nsec=(long)pause_ms*1000000L};nanosleep(&pause,NULL);
    }
    if(result){app_recognition_speech_release_capture();return result;}
    pthread_mutex_lock(&speech.lock);
    speech.token=token;
    if(current(job->epoch)){speech.playing=1;++speech.revision;}
    pthread_mutex_unlock(&speech.lock);
    int16_t pcm[RV1106_PCM_SAMPLES];size_t position=0;uint64_t blocked_since=0;
    while(position<audio->output_samples) {
        if(!current(job->epoch)){result=-ECANCELED;break;}
        size_t count=rec_speech_pcm(audio,position,pcm,RV1106_PCM_SAMPLES);
        if(!count){result=-EPROTO;break;}
        result=rv1106_media_prompt_write(token,pcm,count);
        if(result==-EAGAIN||result==-ENOBUFS) {
            uint64_t now=rec_millis();if(!blocked_since)blocked_since=now;
            if(now-blocked_since>1500u){result=-ETIMEDOUT;break;}
            struct timespec delay={.tv_nsec=10000000L};nanosleep(&delay,NULL);continue;
        }
        if(result)break;
        blocked_since=0;position+=count;
    }
    rec_erase(pcm,sizeof(pcm));
    if(result||!current(job->epoch))rv1106_media_prompt_cancel(token);
    int ended=rv1106_media_prompt_end(token);
    app_recognition_speech_release_capture();
    if(!result)result=ended;
    pthread_mutex_lock(&speech.lock);
    if(speech.token==token)speech.token=0;
    speech.playing=0;++speech.revision;
    pthread_mutex_unlock(&speech.lock);
    return current(job->epoch)?result:-ECANCELED;
}
static void *worker(void *unused) {
    (void)unused;
    pthread_mutex_lock(&speech.lock);
    while(!atomic_load(&speech.stopping)) {
        while(!speech.count&&!atomic_load(&speech.stopping))pthread_cond_wait(&speech.wake,&speech.lock);
        if(atomic_load(&speech.stopping))break;
        SpeechJob job=speech.queue[speech.head];rec_erase(&speech.queue[speech.head],sizeof(SpeechJob));
        speech.head=(speech.head+1u)%SPEECH_QUEUE;--speech.count;
        if(!current(job.epoch))continue;
        RecCredentials credentials=speech.credentials;speech.busy=1;
        pthread_mutex_unlock(&speech.lock);
        RecHttpControl control={.cancel_epoch=&speech.epoch,.expected_epoch=job.epoch,
            .stop=&speech.stopping,.submission_enabled=&speech.allowed};
        RecSpeechAudio audio={0};
        int result=rec_speech_fetch(&credentials,job.request_id,job.item_id,&control,&audio);
        rec_erase(&credentials,sizeof(credentials));
        if(!result)result=play_audio(&job,&audio);
        rec_speech_audio_clear(&audio);
        pthread_mutex_lock(&speech.lock);
        if(current(job.epoch)) {
            if(result&&result!=-ECANCELED)snprintf(speech.error,sizeof(speech.error),"%s",error_text(result));
            else if(!result)speech.error[0]=0;
        }
        speech.busy=0;++speech.revision;pthread_cond_broadcast(&speech.idle);
    }
    speech.busy=0;speech.playing=0;pthread_cond_broadcast(&speech.idle);
    pthread_mutex_unlock(&speech.lock);return NULL;
}
int app_recognition_speech_init(void) {
    pthread_mutex_lock(&speech.lock);
    if(speech.initialized){pthread_mutex_unlock(&speech.lock);return 0;}
    atomic_init(&speech.stopping,0);atomic_init(&speech.allowed,0);atomic_init(&speech.epoch,1);
    speech.runtime=speech.monitor=speech.voice=speech.visible=speech.busy=speech.playing=speech.business=0;
    speech.head=speech.count=speech.latest_count=speech.seen_next=0;
    speech.token=speech.gate_since_ms=speech.latest_created_ms=speech.latest_revision=0;
    speech.revision=1;speech.latest_request[0]=speech.error[0]=0;
    rec_erase(speech.seen,sizeof(speech.seen));rec_erase(&speech.credentials,sizeof(speech.credentials));
    int result=pthread_create(&speech.thread,NULL,worker,NULL);
    if(!result)speech.initialized=1;
    pthread_mutex_unlock(&speech.lock);return result?-result:0;
}
void app_recognition_speech_runtime_stop(void) {
    pthread_mutex_lock(&speech.lock);
    if(!speech.initialized){pthread_mutex_unlock(&speech.lock);return;}
    speech.runtime=0;uint64_t token=gate_locked();
    speech.latest_count=0;speech.latest_created_ms=speech.latest_revision=0;speech.latest_request[0]=0;
    rec_erase(speech.latest,sizeof(speech.latest));rec_erase(speech.seen,sizeof(speech.seen));
    rec_erase(&speech.credentials,sizeof(speech.credentials));speech.error[0]=0;
    pthread_mutex_unlock(&speech.lock);
    if(token)rv1106_media_prompt_cancel(token);
    pthread_mutex_lock(&speech.lock);
    while(speech.busy)pthread_cond_wait(&speech.idle,&speech.lock);
    pthread_mutex_unlock(&speech.lock);
}
static int start_failure(int result) {
    /* Monitoring remains usable when its optional speech worker cannot start.
     * Drop any old runtime credentials/work and expose a product-level status. */
    app_recognition_speech_runtime_stop();
    pthread_mutex_lock(&speech.lock);
    snprintf(speech.error,sizeof(speech.error),"%s","语音播报暂时不可用，请稍后重试");
    ++speech.revision;pthread_mutex_unlock(&speech.lock);return result;
}
int app_recognition_speech_runtime_start(const AppRecognitionRuntimeConfig *config) {
    if(!config||!config->server||!config->device_id||!config->mqtt_token||
       !config->binding_epoch||!rec_id_valid(config->device_id))return start_failure(-EINVAL);
    RecCredentials credentials={0};
    if(strlen(config->server)>=sizeof(credentials.server)||strlen(config->mqtt_token)>=sizeof(credentials.token)||
       (config->ca_file&&strlen(config->ca_file)>=sizeof(credentials.ca_file)))return start_failure(-E2BIG);
    snprintf(credentials.server,sizeof(credentials.server),"%s",config->server);
    snprintf(credentials.device_id,sizeof(credentials.device_id),"%s",config->device_id);
    snprintf(credentials.token,sizeof(credentials.token),"%s",config->mqtt_token);
    if(config->ca_file)snprintf(credentials.ca_file,sizeof(credentials.ca_file),"%s",config->ca_file);
    credentials.binding_epoch=config->binding_epoch;
    int result=app_recognition_speech_init();if(result){rec_erase(&credentials,sizeof(credentials));return start_failure(result);}
    app_recognition_speech_runtime_stop();
    pthread_mutex_lock(&speech.lock);speech.credentials=credentials;speech.runtime=1;gate_locked();++speech.revision;
    pthread_mutex_unlock(&speech.lock);rec_erase(&credentials,sizeof(credentials));return 0;
}
void app_recognition_speech_shutdown(void) {
    app_recognition_speech_runtime_stop();
    pthread_mutex_lock(&speech.lock);
    if(!speech.initialized){pthread_mutex_unlock(&speech.lock);return;}
    atomic_store(&speech.stopping,1);atomic_store(&speech.allowed,0);
    pthread_cond_signal(&speech.wake);pthread_mutex_unlock(&speech.lock);
    pthread_join(speech.thread,NULL);
    pthread_mutex_lock(&speech.lock);
    speech.initialized=0;speech.monitor=speech.voice=speech.visible=0;
    rec_erase(speech.queue,sizeof(speech.queue));rec_erase(speech.latest,sizeof(speech.latest));
    pthread_mutex_unlock(&speech.lock);
}
void app_recognition_speech_monitor(int enabled) {
    pthread_mutex_lock(&speech.lock);
    if(speech.monitor==!!enabled){pthread_mutex_unlock(&speech.lock);return;}
    speech.monitor=!!enabled;uint64_t token=speech.initialized?gate_locked():0;++speech.revision;
    pthread_mutex_unlock(&speech.lock);if(token)rv1106_media_prompt_cancel(token);
}
void app_recognition_speech_business(int active) {
    pthread_mutex_lock(&speech.lock);
    if(speech.business==!!active){pthread_mutex_unlock(&speech.lock);return;}
    speech.business=!!active;uint64_t token=speech.initialized?gate_locked():0;++speech.revision;
    pthread_mutex_unlock(&speech.lock);if(token)rv1106_media_prompt_cancel(token);
}
int app_recognition_set_speech_enabled(int enabled) {
    if(enabled!=0&&enabled!=1)return -EINVAL;
    pthread_mutex_lock(&speech.lock);
    if(!speech.initialized){pthread_mutex_unlock(&speech.lock);return -ENODEV;}
    if(speech.voice==enabled){pthread_mutex_unlock(&speech.lock);return 0;}
    speech.voice=enabled;uint64_t token=gate_locked();speech.error[0]=0;++speech.revision;
    pthread_mutex_unlock(&speech.lock);if(token)rv1106_media_prompt_cancel(token);return 0;
}
void app_recognition_set_page_visible(int visible) {
    pthread_mutex_lock(&speech.lock);
    if(speech.visible==!!visible){pthread_mutex_unlock(&speech.lock);return;}
    speech.visible=!!visible;
    uint64_t token=speech.initialized?gate_locked():0;++speech.revision;
    pthread_mutex_unlock(&speech.lock);if(token)rv1106_media_prompt_cancel(token);
}
void app_recognition_stop_speech(void) {
    pthread_mutex_lock(&speech.lock);
    uint64_t token=speech.initialized?cancel_locked():0;speech.gate_since_ms=rec_millis();
    pthread_mutex_unlock(&speech.lock);if(token)rv1106_media_prompt_cancel(token);
}
void app_recognition_speech_offer(const AppRecognitionTask *task) {
    if(!task||!rec_id_valid(task->request_id)||!task->status_revision||
       !task->created_mono_ms||task->result_count>SPEECH_QUEUE)return;
    uint64_t cancel=0;
    pthread_mutex_lock(&speech.lock);
    if(!speech.initialized||!speech.runtime){pthread_mutex_unlock(&speech.lock);return;}
    int same=!strcmp(task->request_id,speech.latest_request);
    if((same&&task->status_revision<=speech.latest_revision)||
       (!same&&task->created_mono_ms<speech.latest_created_ms)){
        pthread_mutex_unlock(&speech.lock);return;
    }
    if(!same) {
        cancel=cancel_locked();
        snprintf(speech.latest_request,sizeof(speech.latest_request),"%s",task->request_id);
        speech.latest_created_ms=task->created_mono_ms;
    }
    speech.latest_revision=task->status_revision;speech.latest_count=0;speech.error[0]=0;
    for(unsigned i=0;i<task->result_count;++i) {
        const AppRecognitionResult *item=&task->results[i];
        int ready=item->speech_ready&&!strcmp(item->speech_status,"ready")&&
            !strcmp(item->status,"succeeded")&&strcmp(item->output_mode,"text")&&rec_id_valid(item->item_id);
        /* Speak ready results immediately. Another scheme still synthesizing
         * must not hold up an already playable summary; seen_locked keeps
         * subsequent revisions from replaying it. */
        if(!ready)continue;
        SpeechJob job={.revision=task->status_revision,.created_ms=task->created_mono_ms};
        snprintf(job.request_id,sizeof(job.request_id),"%s",task->request_id);
        snprintf(job.item_id,sizeof(job.item_id),"%s",item->item_id);
        speech.latest[speech.latest_count++]=job;
        if(!seen_locked(&job)&&atomic_load(&speech.allowed)&&job.created_ms>speech.gate_since_ms)
            if(queue_locked(&job))snprintf(speech.error,sizeof(speech.error),"待播报内容较多，请稍后重试");
    }
    ++speech.revision;pthread_mutex_unlock(&speech.lock);
    if(cancel)rv1106_media_prompt_cancel(cancel);
}
int app_recognition_replay(void) {
    pthread_mutex_lock(&speech.lock);
    if(!speech.initialized||!atomic_load(&speech.allowed)){pthread_mutex_unlock(&speech.lock);return -EACCES;}
    if(!speech.latest_count){pthread_mutex_unlock(&speech.lock);return -EAGAIN;}
    uint64_t token=cancel_locked();speech.error[0]=0;
    for(unsigned i=0;i<speech.latest_count;++i)queue_locked(&speech.latest[i]);
    pthread_mutex_unlock(&speech.lock);if(token)rv1106_media_prompt_cancel(token);return 0;
}
void app_recognition_speech_snapshot(AppRecognitionSnapshot *out) {
    if(!out)return;
    pthread_mutex_lock(&speech.lock);
    out->speech_enabled=speech.voice;out->speech_playing=speech.playing;
    out->speech_available=speech.runtime&&speech.latest_count>0;
    snprintf(out->speech_error,sizeof(out->speech_error),"%s",speech.error);
    out->revision+=speech.revision;
    pthread_mutex_unlock(&speech.lock);
}
