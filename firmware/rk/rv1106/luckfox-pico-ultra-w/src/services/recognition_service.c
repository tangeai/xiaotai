/* SPDX-License-Identifier: MIT
 * Recognition is a bounded, optional product service. One serial HTTP worker
 * owns credentials/tasks; the hardware observer only copies real PCM in RAM. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "recognition_internal.h"
#include "app_recognition_speech.h"
#include "app_pcm_broker.h"
#include "device_flow.h"
#include <errno.h>
#include <fcntl.h>
#include <openssl/sha.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <unistd.h>

#define NOTIFY_SLOTS 4u
#define SPEECH_POLL_MS UINT64_C(1000)
#define SPEECH_WAIT_MS UINT64_C(120000)
typedef struct {
    AppRecognitionTask task;
    RecSegment *held;
    uint64_t serial, next_query_ms, speech_deadline_ms;
    unsigned post_attempts, missing_queries, query_failures;
    unsigned work_epoch;
    int used, active, post_inflight, needs_query;
    unsigned char fingerprint[SHA256_DIGEST_LENGTH];
} TaskSlot;
typedef struct { char json[APP_RECOGNITION_MQTT_JSON_MAX+8];size_t bytes;unsigned binding; } Notice;
static struct {
    pthread_mutex_t lock, capture_lock, notify_lock;
    pthread_t worker;
    atomic_bool stop, requested_enabled, runtime_active, invalidated;
    atomic_uint cancel_epoch, binding_generation, active_tasks, occupied_tasks, cooldown_seconds;
    atomic_uint refresh_requested, query_requested, enable_after_ms32;
    int initialized, running, listener_enabled, display_slot, blocked;
    int speech_capture_reserved; /* capture_lock; owned by the speech worker. */
    uint64_t serial;
    RecCredentials credentials;
    char retained_device[65];uint64_t retained_binding;
    RecConfig config;
    RecCapture capture;
    TaskSlot tasks[APP_RECOGNITION_MAX_TASKS];
    AppRecognitionSnapshot snapshot;
    Notice notices[NOTIFY_SLOTS];unsigned notice_head, notice_count;
} service={.lock=PTHREAD_MUTEX_INITIALIZER,.capture_lock=PTHREAD_MUTEX_INITIALIZER,
    .notify_lock=PTHREAD_MUTEX_INITIALIZER};
static void release_accepted_pcm(void);

static void change_error(const char *message,long http,int code) {
    pthread_mutex_lock(&service.lock);
    snprintf(service.snapshot.error,sizeof(service.snapshot.error),"%s",message?message:"");
    service.snapshot.last_http_status=http;service.snapshot.last_code=code;++service.snapshot.revision;
    pthread_mutex_unlock(&service.lock);
}
static int pending_speech(const AppRecognitionTask *task) {
    for(unsigned i=0;i<task->result_count;++i) {
        const AppRecognitionResult *item=&task->results[i];
        if((!strcmp(item->output_mode,"audio")||!strcmp(item->output_mode,"text_audio"))&&
           (!strcmp(item->speech_status,"pending")||!strcmp(item->speech_status,"synthesizing")))return 1;
    }
    return 0;
}
static int waiting_for_speech(const TaskSlot *slot,uint64_t now) {
    return slot->task.terminal&&slot->speech_deadline_ms&&now<slot->speech_deadline_ms&&pending_speech(&slot->task);
}
static unsigned recount_locked(void) {
    unsigned count=0,occupied=0;uint64_t now=rec_millis();
    for(unsigned i=0;i<APP_RECOGNITION_MAX_TASKS;++i)if(service.tasks[i].used) {
        int active=service.tasks[i].active||service.tasks[i].post_inflight;
        if(active)++count;
        if(active||waiting_for_speech(&service.tasks[i],now))++occupied;
    }
    atomic_store(&service.active_tasks,count);atomic_store(&service.occupied_tasks,occupied);return count;
}
static void expire_speech_queries(void) {
    uint64_t now=rec_millis();
    pthread_mutex_lock(&service.lock);
    for(unsigned i=0;i<APP_RECOGNITION_MAX_TASKS;++i) {
        TaskSlot *slot=&service.tasks[i];
        if(slot->used&&slot->task.terminal&&slot->needs_query&&!waiting_for_speech(slot,now))slot->needs_query=0;
    }
    recount_locked();pthread_mutex_unlock(&service.lock);
}
static int find_locked(const char *request_id) {
    for(unsigned i=0;i<APP_RECOGNITION_MAX_TASKS;++i)if(service.tasks[i].used&&!strcmp(service.tasks[i].task.request_id,request_id))return (int)i;
    return -1;
}
static int reserve_locked(RecSegment *segment) {
    int selected=-1;uint64_t oldest=UINT64_MAX,now=rec_millis();
    for(unsigned i=0;i<APP_RECOGNITION_MAX_TASKS;++i) {
        TaskSlot *slot=&service.tasks[i];
        if(!slot->used){selected=(int)i;break;}
        if(!slot->active&&!slot->post_inflight&&!slot->held&&!waiting_for_speech(slot,now)&&slot->serial<oldest){oldest=slot->serial;selected=(int)i;}
    }
    if(selected<0)return -1;
    TaskSlot *slot=&service.tasks[selected];rec_erase(slot,sizeof(*slot));
    slot->used=slot->active=1;slot->held=segment;slot->serial=++service.serial;
    slot->work_epoch=segment->work_epoch;
    AppRecognitionTask *task=&slot->task;
    snprintf(task->request_id,sizeof(task->request_id),"%s",segment->request_id);
    snprintf(task->event_id,sizeof(task->event_id),"%s",segment->event_id);
    snprintf(task->status,sizeof(task->status),"unsent");task->submission=APP_RECOGNITION_UNSENT;
    task->segment_index=segment->segment_index;task->config_revision=segment->config_revision;
    task->sample_start=segment->sample_start;task->sample_end=segment->sample_end;
    task->created_mono_ms=task->updated_mono_ms=rec_millis();task->upload_total=segment->samples*2u;
    service.display_slot=selected;recount_locked();++service.snapshot.revision;return selected;
}
static void release_segment(RecSegment *segment) {
    if(!segment)return;
    /* SENDING/RETRY_HELD/ERASING is exclusively worker-owned. Erase outside
     * the PCM mutex so a 60-second buffer never stalls the audio producer. */
    rec_erase(segment->pcm,segment->samples*2u);
    pthread_mutex_lock(&service.capture_lock);segment->samples=0;rec_capture_release(&service.capture,segment);pthread_mutex_unlock(&service.capture_lock);
}
static void clean_erasing_buffers(void) {
    for(unsigned i=0;i<REC_BUFFER_COUNT;++i) {
        pthread_mutex_lock(&service.capture_lock);
        RecSegment *segment=service.capture.buffers[i].state==REC_ERASING?&service.capture.buffers[i]:NULL;
        pthread_mutex_unlock(&service.capture_lock);
        release_segment(segment);
    }
}
static void set_listener(int enabled) {
    if(service.listener_enabled==enabled)return;
    if(!enabled) {
        /* Never hold a recognition lock while waiting for an observer. */
        app_pcm_broker_set(APP_PCM_RECOGNITION,0,NULL,NULL);service.listener_enabled=0;
        return;
    }
    /* Defined below; declaration prevents exposing borrowed PCM to callers. */
}
static void pcm_observer(void *context,const Rv1106PcmFrame *frame) {
    (void)context;
    unsigned epoch=atomic_load(&service.cancel_epoch);
    if(!atomic_load(&service.runtime_active)||!atomic_load(&service.requested_enabled)||atomic_load(&service.invalidated))return;
    pthread_mutex_lock(&service.capture_lock);
    unsigned current_epoch=atomic_load(&service.cancel_epoch);
    if(epoch!=current_epoch||!atomic_load(&service.requested_enabled)||!atomic_load(&service.runtime_active)||atomic_load(&service.invalidated)) {
        if(service.capture.work_epoch!=current_epoch){rec_capture_abort(&service.capture,APP_RECOGNITION_WARMUP,"监听代次变化，旧录音已丢弃",1);service.capture.work_epoch=current_epoch;}
        pthread_mutex_unlock(&service.capture_lock);return;
    }
    if(service.capture.work_epoch!=epoch){rec_capture_abort(&service.capture,APP_RECOGNITION_WARMUP,"监听代次变化，旧录音已丢弃",1);service.capture.work_epoch=epoch;}
    if(service.speech_capture_reserved){pthread_mutex_unlock(&service.capture_lock);return;}
    uint32_t cutoff=atomic_load(&service.enable_after_ms32),frame_ms=(uint32_t)(frame->monotonic_ns/1000000u);
    if(frame->sample_count&&cutoff&&(int32_t)(frame_ms-cutoff)<0){pthread_mutex_unlock(&service.capture_lock);return;}
    if(frame->sample_count&&cutoff)atomic_compare_exchange_strong(&service.enable_after_ms32,&cutoff,0);
    if(atomic_load(&service.runtime_active)&&atomic_load(&service.requested_enabled)&&!atomic_load(&service.invalidated))
        rec_capture_feed(&service.capture,frame,atomic_load(&service.occupied_tasks)<APP_RECOGNITION_MAX_TASKS);
    if(atomic_load(&service.cancel_epoch)!=epoch)rec_capture_abort(&service.capture,APP_RECOGNITION_WARMUP,"监听已停止，旧录音已丢弃",1);
    pthread_mutex_unlock(&service.capture_lock);
}
static int start_listener(void) {
    if(service.listener_enabled)return 0;
    int result=app_pcm_broker_set(APP_PCM_RECOGNITION,1,pcm_observer,NULL);
    if(!result)service.listener_enabled=1;
    else change_error("声音监听初始化失败",0,result);
    return result;
}
static int can_capture(void) {
    return atomic_load(&service.runtime_active)&&atomic_load(&service.requested_enabled)&&
        !atomic_load(&service.invalidated)&&service.config.valid&&service.config.effective_enabled&&!service.blocked;
}
static void reflect_capture(void) {
    AppRecognitionSnapshot *view=calloc(1,sizeof(*view));if(!view)return;
    pthread_mutex_lock(&service.capture_lock);rec_capture_snapshot(&service.capture,view);pthread_mutex_unlock(&service.capture_lock);
    Rv1106ListenSnapshot hardware={0};int have_hardware=!rv1106_media_listen_snapshot(&hardware);
    view->enabled=service.listener_enabled&&can_capture();view->active_tasks=atomic_load(&service.active_tasks);
    if(have_hardware){view->aed_ready=hardware.aed_ready;view->automatic_supported=hardware.automatic_supported;if(hardware.error)view->detector_error=hardware.error;}
    pthread_mutex_lock(&service.lock);int changed=0;
#define CAPTURE_FIELD(name) do { if(memcmp(&service.snapshot.name,&view->name,sizeof(view->name))){memcpy(&service.snapshot.name,&view->name,sizeof(view->name));changed=1;} } while(0)
    CAPTURE_FIELD(state);CAPTURE_FIELD(preroll_ms);CAPTURE_FIELD(capture_epoch);CAPTURE_FIELD(sample_end);
    CAPTURE_FIELD(gaps);CAPTURE_FIELD(dropped_samples);CAPTURE_FIELD(segment_index);CAPTURE_FIELD(event_ms);
    CAPTURE_FIELD(tail_remaining_ms);CAPTURE_FIELD(pending_segments);CAPTURE_FIELD(rms_dbfs);CAPTURE_FIELD(aed_db);
    CAPTURE_FIELD(aed_event);CAPTURE_FIELD(aed_loud);CAPTURE_FIELD(detector_error);CAPTURE_FIELD(aed_ready);
    CAPTURE_FIELD(automatic_supported);CAPTURE_FIELD(status);CAPTURE_FIELD(event_id);CAPTURE_FIELD(trigger);
    CAPTURE_FIELD(enabled);CAPTURE_FIELD(active_tasks);
    CAPTURE_FIELD(cooldown_seconds);CAPTURE_FIELD(cooldown_remaining_ms);
#undef CAPTURE_FIELD
    if(changed)++service.snapshot.revision;
    pthread_mutex_unlock(&service.lock);free(view);
}
static void progress_upload(void *context,size_t sent,size_t total) {
    TaskSlot *slot=context;
    pthread_mutex_lock(&service.lock);
    if(slot->post_inflight){slot->task.upload_bytes=sent;slot->task.upload_total=total;++service.snapshot.revision;}
    pthread_mutex_unlock(&service.lock);
}
static RecHttpControl control_for(int uploading,TaskSlot *slot) {
    RecHttpControl control={.cancel_epoch=&service.cancel_epoch,
        .expected_epoch=uploading&&slot?slot->work_epoch:atomic_load(&service.cancel_epoch),.binding_epoch=&service.binding_generation,
        .expected_binding=atomic_load(&service.binding_generation),.stop=&service.stop,
        .submission_enabled=uploading?&service.requested_enabled:NULL,
        .progress=uploading?progress_upload:NULL,.progress_context=slot};return control;
}
static void handle_auth_error(const RecHttpResult *reply) {
    if(reply->http_status==401||reply->business_code==401)device_auth_request_restart();
    if(reply->http_status==410||reply->business_code==6006){app_recognition_invalidate_binding();device_auth_request_restart();}
}
static int merge_task(const cJSON *json) {
    AppRecognitionTask *remote=calloc(1,sizeof(*remote));char error[512]={0};
    if(!remote){change_error("识别结果内存不足",0,-ENOMEM);return -ENOMEM;}
    int parsed=rec_parse_task(json,service.credentials.device_id,remote,error,sizeof(error));
    if(parsed){change_error(error,200,parsed);rec_erase(remote,sizeof(*remote));free(remote);return parsed;}
    int offer_speech=0;
    pthread_mutex_lock(&service.lock);
    int index=find_locked(remote->request_id);
    if(index>=0&&!atomic_load(&service.invalidated)) {
        TaskSlot *slot=&service.tasks[index];AppRecognitionTask *local=&slot->task;
        if(remote->status_revision>local->status_revision) {
            snprintf(local->status,sizeof(local->status),"%s",remote->status);
            snprintf(local->error,sizeof(local->error),"%s",remote->error);
            local->status_revision=remote->status_revision;local->terminal=remote->terminal;
            local->result_count=remote->result_count;memcpy(local->results,remote->results,sizeof(local->results));
            for(unsigned i=0;i<local->result_count;++i)for(unsigned j=0;j<service.config.scheme_count;++j)
                if(!strcmp(local->results[i].scheme_id,service.config.schemes[j].id))snprintf(local->results[i].scheme_name,sizeof(local->results[i].scheme_name),"%s",service.config.schemes[j].name);
            local->submission=APP_RECOGNITION_ACCEPTED;local->updated_mono_ms=rec_millis();
            uint64_t now=rec_millis();
            /* Recognition can finish before TTS. Keep a bounded, independent
             * compensation window; revisions/reconnects must never renew it. */
            if(remote->terminal&&pending_speech(remote)&&!slot->speech_deadline_ms)slot->speech_deadline_ms=now+SPEECH_WAIT_MS;
            int speech_wait=waiting_for_speech(slot,now);
            slot->active=!remote->terminal;slot->needs_query=slot->active||speech_wait;
            slot->next_query_ms=now+(speech_wait?SPEECH_POLL_MS:3000);slot->query_failures=0;
            /* HTTP and MQTT can complete tasks out of order.
             * Keep every valid task revision, but presentation follows local
             * creation order, never response arrival time (or clock ties). */
            if(service.display_slot<0 || !service.tasks[service.display_slot].used ||
               slot->serial>=service.tasks[service.display_slot].serial)
                service.display_slot=index;
            offer_speech=service.display_slot==index;
            recount_locked();++service.snapshot.revision;
            /* Offer the verified, locally-created task after dropping lock.
             * The HTTP payload itself does not carry our creation timestamp. */
            *remote=*local;
        }
    }
    pthread_mutex_unlock(&service.lock);
    if(offer_speech)app_recognition_speech_offer(remote);
    rec_erase(remote,sizeof(*remote));free(remote);return 0;
}
static void drain_notices(void) {
    pthread_mutex_lock(&service.notify_lock);
    int pending=service.notice_count!=0;
    pthread_mutex_unlock(&service.notify_lock);
    Notice *copy=pending?malloc(sizeof(*copy)):NULL;
    if(!copy){release_accepted_pcm();return;}
    for(unsigned i=0;i<NOTIFY_SLOTS;++i) {
        pthread_mutex_lock(&service.notify_lock);
        if(!service.notice_count){pthread_mutex_unlock(&service.notify_lock);break;}
        *copy=service.notices[service.notice_head];rec_erase(&service.notices[service.notice_head],sizeof(Notice));
        service.notice_head=(service.notice_head+1u)%NOTIFY_SLOTS;--service.notice_count;
        pthread_mutex_unlock(&service.notify_lock);
        if(copy->binding==atomic_load(&service.binding_generation)&&!atomic_load(&service.invalidated)) {
            cJSON *json=rec_json_parse(copy->json,copy->bytes,APP_RECOGNITION_MQTT_JSON_MAX);
            if(json){merge_task(json);cJSON_Delete(json);}else atomic_fetch_or(&service.query_requested,1u);
        }
    }
    rec_erase(copy,sizeof(*copy));free(copy);release_accepted_pcm();
}
static void disable_recording(const char *reason,AppRecognitionState state) {
    set_listener(0);
    pthread_mutex_lock(&service.capture_lock);rec_capture_enable(&service.capture,0,reason);
    service.capture.state=state;pthread_mutex_unlock(&service.capture_lock);
}
static int fetch_config(void) {
    RecHttpResult reply;RecHttpControl control=control_for(0,NULL);RecConfig config={0};char error[512]={0};
    int result=rec_http_get(&service.credentials,"/v1/recognition/config",&control,&reply);
    handle_auth_error(&reply);
    if(!result&&reply.http_status==200&&reply.business_code==200)result=rec_parse_config(reply.json,&config,error,sizeof(error));
    else if(!result)result=-EACCES;
    if(!result&&!atomic_load(&service.invalidated)) {
        service.config=config;service.blocked=0;
        pthread_mutex_lock(&service.capture_lock);rec_capture_configure(&service.capture,config.cap_samples,config.revision);pthread_mutex_unlock(&service.capture_lock);
        pthread_mutex_lock(&service.lock);
        service.snapshot.config_valid=1;service.snapshot.config_revision=config.revision;
        service.snapshot.effective_enabled=config.effective_enabled;service.snapshot.text_capable=config.text_capable;
        service.snapshot.cap_samples=config.cap_samples;service.snapshot.scheme_count=config.scheme_count;
        service.snapshot.monthly_limit=config.monthly_limit;service.snapshot.used=config.used;
        service.snapshot.remaining=config.used>=config.monthly_limit?0:config.monthly_limit-config.used;
        service.snapshot.schemes[0]=0;
        size_t at=0;
        for(unsigned i=0;i<config.scheme_count;++i){int n=snprintf(service.snapshot.schemes+at,sizeof(service.snapshot.schemes)-at,"%s%s (%s)",i?"\n":"",config.schemes[i].name,config.schemes[i].output_mode);if(n<0||(size_t)n>=sizeof(service.snapshot.schemes)-at)break;at+=(size_t)n;}
        snprintf(service.snapshot.error,sizeof(service.snapshot.error),"%s",config.reason);
        service.snapshot.last_http_status=reply.http_status;service.snapshot.last_code=reply.business_code;++service.snapshot.revision;
        pthread_mutex_unlock(&service.lock);
        if(!config.effective_enabled)disable_recording(config.reason,APP_RECOGNITION_SUSPENDED);
    } else {
        service.config.valid=0;
        pthread_mutex_lock(&service.lock);service.snapshot.config_valid=0;service.snapshot.effective_enabled=0;pthread_mutex_unlock(&service.lock);
        const char *message=error[0]?error:reply.error[0]?reply.error:reply.http_status==429?"识别额度不足或服务限流":reply.http_status==503?"识别模型服务不可用":reply.http_status==403?"设备识别归属无效":"无法读取识别配置";
        change_error(message,reply.http_status,reply.business_code);
        disable_recording(message,APP_RECOGNITION_SUSPENDED);
    }
    rec_http_result_clear(&reply);return result;
}
static void local_rejection(TaskSlot *slot,const char *error,long status,int code) {
    pthread_mutex_lock(&service.lock);
    slot->active=0;slot->task.terminal=1;slot->needs_query=0;
    slot->task.submission=APP_RECOGNITION_REJECTED;slot->task.submission_abandoned=1;
    snprintf(slot->task.status,sizeof(slot->task.status),"rejected");snprintf(slot->task.error,sizeof(slot->task.error),"%s",error);
    slot->task.http_status=status;slot->task.updated_mono_ms=rec_millis();recount_locked();++service.snapshot.revision;
    pthread_mutex_unlock(&service.lock);change_error(error,status,code);
}
static void upload_slot(TaskSlot *slot) {
    RecSegment *segment=slot->held;if(!segment)return;
    unsigned char digest[SHA256_DIGEST_LENGTH];SHA256((const unsigned char *)segment->pcm,segment->samples*2u,digest);
    if(slot->post_attempts&&memcmp(digest,slot->fingerprint,sizeof(digest))) {
        local_rejection(slot,"冻结录音指纹改变，禁止重传",0,-EPROTO);slot->held=NULL;release_segment(segment);return;
    }
    if(!slot->post_attempts)memcpy(slot->fingerprint,digest,sizeof(digest));
    rec_erase(digest,sizeof(digest));
    if(!can_capture()||atomic_load(&service.stop)||slot->work_epoch!=atomic_load(&service.cancel_epoch)) {
        pthread_mutex_lock(&service.lock);slot->task.submission_abandoned=1;slot->active=slot->task.submission==APP_RECOGNITION_SUBMISSION_UNKNOWN;slot->held=NULL;
        if(!slot->active){slot->task.terminal=1;snprintf(slot->task.status,sizeof(slot->task.status),"not_submitted");}
        recount_locked();pthread_mutex_unlock(&service.lock);
        release_segment(segment);return;
    }
    pthread_mutex_lock(&service.lock);slot->post_inflight=1;++slot->post_attempts;
    slot->task.submission=APP_RECOGNITION_UPLOADING;snprintf(slot->task.status,sizeof(slot->task.status),"uploading");
    slot->task.upload_bytes=0;slot->task.upload_total=segment->samples*2u;++service.snapshot.revision;pthread_mutex_unlock(&service.lock);
    RecHttpControl control=control_for(1,slot);RecHttpResult reply;
    int result=rec_http_post(&service.credentials,segment,&control,&reply);
    /* A notification may have beaten the HTTP response. Apply it first; the
     * later HTTP revision cannot roll the task backwards or free PCM early. */
    drain_notices();handle_auth_error(&reply);
    if(!result&&(reply.http_status==200||reply.http_status==202)&&reply.business_code==200)merge_task(reply.json);
    pthread_mutex_lock(&service.lock);slot->post_inflight=0;slot->task.http_status=reply.http_status;
    int accepted=slot->task.submission==APP_RECOGNITION_ACCEPTED;
    pthread_mutex_unlock(&service.lock);
    if(accepted) {
        pthread_mutex_lock(&service.lock);slot->held=NULL;slot->task.upload_bytes=slot->task.upload_total;
        if(reply.http_status==202&&service.config.used<INT64_MAX-(int64_t)service.config.scheme_count){service.config.used+=(int64_t)service.config.scheme_count;service.snapshot.used=service.config.used;service.snapshot.remaining=service.config.used>=service.config.monthly_limit?0:service.config.monthly_limit-service.config.used;}
        recount_locked();++service.snapshot.revision;pthread_mutex_unlock(&service.lock);release_segment(segment);
    } else if(!reply.request_started) {
        local_rejection(slot,reply.error[0]?reply.error:"识别请求未发出",reply.http_status,result);
        slot->held=NULL;release_segment(segment);
    } else if((reply.http_status>=400&&reply.http_status<500&&reply.http_status!=408)||reply.http_status==503) {
        const char *reason=reply.http_status==429?"识别额度不足或服务限流":reply.http_status==409?"识别配置或幂等冲突，旧片段未改用途重传":reply.http_status==401?"识别凭证失效，等待刷新":reply.http_status==403?"设备归属无效":reply.http_status==503?"识别模型服务不可用":reply.http_status==413?"录音超过服务大小限制":"识别格式或配置被拒绝";
        local_rejection(slot,reason,reply.http_status,reply.business_code);slot->held=NULL;release_segment(segment);
        if(reply.http_status==409)atomic_store(&service.refresh_requested,1);
        else {service.blocked=1;snprintf(service.config.reason,sizeof(service.config.reason),"%s",reason);disable_recording(reason,APP_RECOGNITION_SUSPENDED);}
    } else {
        pthread_mutex_lock(&service.lock);
        slot->task.submission=APP_RECOGNITION_SUBMISSION_UNKNOWN;snprintf(slot->task.status,sizeof(slot->task.status),"submission_unknown");
        snprintf(slot->task.error,sizeof(slot->task.error),"%s",reply.error[0]?reply.error:"上传是否受理待确认，将查询原编号");
        slot->active=1;slot->needs_query=1;slot->next_query_ms=rec_millis()+1000;
        int abandon=!can_capture()||slot->post_attempts>=3;
        if(abandon){slot->task.submission_abandoned=1;slot->held=NULL;}
        recount_locked();++service.snapshot.revision;pthread_mutex_unlock(&service.lock);
        if(abandon)release_segment(segment);else {pthread_mutex_lock(&service.capture_lock);segment->state=REC_RETRY_HELD;pthread_mutex_unlock(&service.capture_lock);}
    }
    rec_http_result_clear(&reply);
}
static void query_slot(TaskSlot *slot) {
    char path[128];snprintf(path,sizeof(path),"/v1/recognition/requests/%s",slot->task.request_id);
    RecHttpControl control=control_for(0,NULL);RecHttpResult reply;
    int result=rec_http_get(&service.credentials,path,&control,&reply);handle_auth_error(&reply);drain_notices();
    if(!result&&reply.http_status==200&&reply.business_code==200) {
        result=merge_task(reply.json);
        pthread_mutex_lock(&service.lock);
        uint64_t now=rec_millis();int speech_wait=waiting_for_speech(slot,now);
        slot->query_failures=0;slot->next_query_ms=now+(result?30000:speech_wait?SPEECH_POLL_MS:3000);
        if(slot->task.terminal)slot->needs_query=speech_wait;
        pthread_mutex_unlock(&service.lock);
        if(slot->task.submission==APP_RECOGNITION_ACCEPTED&&slot->held){RecSegment *segment=slot->held;slot->held=NULL;release_segment(segment);}
    } else if(!result&&reply.http_status==404&&slot->task.submission==APP_RECOGNITION_SUBMISSION_UNKNOWN) {
        ++slot->missing_queries;
        /* One 404 is never proof the original POST was not accepted. Query
         * twice with bounded delay; any replay keeps all original fields. */
        slot->next_query_ms=rec_millis()+(slot->missing_queries<2?3000:6000);
        if(slot->missing_queries>=2&&slot->held&&slot->post_attempts<3&&can_capture())upload_slot(slot);
    } else {
        ++slot->query_failures;unsigned shift=slot->query_failures>3?3:slot->query_failures;
        slot->next_query_ms=rec_millis()+(UINT64_C(3000)<<shift);
        change_error(reply.error[0]?reply.error:reply.http_status==404?"任务暂未找到，原编号待核对":"识别结果查询失败，保留原任务",reply.http_status,reply.business_code);
    }
    rec_http_result_clear(&reply);
}
static void retire_unsent_and_abandon(void) {
    for(unsigned i=0;i<APP_RECOGNITION_MAX_TASKS;++i) {
        TaskSlot *slot=&service.tasks[i];RecSegment *held=NULL;
        pthread_mutex_lock(&service.lock);
        if(slot->used&&!slot->post_inflight&&slot->held) {
            held=slot->held;slot->held=NULL;slot->task.submission_abandoned=1;
            if(slot->task.submission==APP_RECOGNITION_UNSENT){slot->active=0;slot->task.terminal=1;snprintf(slot->task.status,sizeof(slot->task.status),"not_submitted");}
        }
        recount_locked();pthread_mutex_unlock(&service.lock);release_segment(held);
    }
}
static void release_accepted_pcm(void) {
    for(unsigned i=0;i<APP_RECOGNITION_MAX_TASKS;++i) {
        pthread_mutex_lock(&service.lock);TaskSlot *slot=&service.tasks[i];RecSegment *segment=NULL;
        if(slot->used&&slot->task.submission==APP_RECOGNITION_ACCEPTED&&!slot->post_inflight&&slot->held){segment=slot->held;slot->held=NULL;recount_locked();}
        pthread_mutex_unlock(&service.lock);release_segment(segment);
    }
}
/* Overflow notifications request compensation, not a fresh polling deadline.
 * Preserving each task's deadline coalesces repeated QoS/oversized notices and
 * retains network-failure backoff. One-time runtime reconnect may accelerate
 * it; completed recognition is polled only while its speech is still pending. */
static void request_task_queries(unsigned flags) {
    uint64_t now=rec_millis();
    pthread_mutex_lock(&service.lock);
    for(unsigned i=0;i<APP_RECOGNITION_MAX_TASKS;++i) {
        TaskSlot *slot=&service.tasks[i];
        if(!slot->used)continue;
        if(slot->active||slot->post_inflight||waiting_for_speech(slot,now)) {
            slot->needs_query=1;
            if(flags&4u)slot->next_query_ms=0; /* One-time runtime reconnect. */
        }
    }
    pthread_mutex_unlock(&service.lock);
}
static void *recognition_worker(void *unused) {
    (void)unused;uint64_t next_config_retry=0,next_listener_retry=0;unsigned query_cursor=0;int prefer_upload=0;
    while(!atomic_load(&service.stop)) {
        if(atomic_load(&service.invalidated))break;
        unsigned cutoff=atomic_load(&service.enable_after_ms32);
        if(cutoff&&(int32_t)((uint32_t)rec_millis()-cutoff)>1000)
            atomic_compare_exchange_strong(&service.enable_after_ms32,&cutoff,0);
        drain_notices();expire_speech_queries();
        unsigned work_epoch=atomic_load(&service.cancel_epoch);int epoch_changed=0;
        pthread_mutex_lock(&service.capture_lock);
        if(service.capture.work_epoch!=work_epoch){rec_capture_abort(&service.capture,atomic_load(&service.requested_enabled)?APP_RECOGNITION_WARMUP:APP_RECOGNITION_OFF,"监听代次变化，旧录音已丢弃",1);service.capture.work_epoch=work_epoch;epoch_changed=1;}
        pthread_mutex_unlock(&service.capture_lock);
        if(epoch_changed)retire_unsent_and_abandon();
        unsigned query_flags=atomic_exchange(&service.query_requested,0);
        if(query_flags)request_task_queries(query_flags);
        int requested=atomic_load(&service.requested_enabled);
        if(!requested){disable_recording("监听已停止，未提交录音已丢弃",APP_RECOGNITION_OFF);retire_unsent_and_abandon();next_listener_retry=0;}
        clean_erasing_buffers();
        /* A valid configuration can still suspend capture (quota, policy or
         * unavailable model). Do not depend solely on a cloud notification to
         * recover; notifications can be lost while the device reconnects. */
        int retry_config=!service.config.valid||!service.config.effective_enabled||service.blocked;
        if(service.credentials.server[0]&&(atomic_exchange(&service.refresh_requested,0)||
           (requested&&retry_config&&rec_millis()>=next_config_retry))) {
            (void)fetch_config();
            /* Also pace successful-but-disabled replies; otherwise exhausted
             * quota would cause a GET on every 100 ms worker iteration. */
            next_config_retry=rec_millis()+30000;
        }
        if(atomic_load(&service.stop))break;
        if(can_capture()) {
            pthread_mutex_lock(&service.capture_lock);rec_capture_enable(&service.capture,1,NULL);pthread_mutex_unlock(&service.capture_lock);
            if(!service.listener_enabled&&rec_millis()>=next_listener_retry&&start_listener()) {
                next_listener_retry=rec_millis()+5000;
                pthread_mutex_lock(&service.capture_lock);rec_capture_abort(&service.capture,APP_RECOGNITION_ERROR,"声音监听初始化失败，5秒后重试",1);pthread_mutex_unlock(&service.capture_lock);
            }
            pthread_mutex_lock(&service.capture_lock);rec_capture_pump(&service.capture);pthread_mutex_unlock(&service.capture_lock);
        } else if(requested)disable_recording(service.credentials.server[0]?service.config.reason[0]?service.config.reason:"识别服务尚未就绪":"识别服务未配置",APP_RECOGNITION_SUSPENDED);
        reflect_capture();
        int queried=0,sealed_now=0;
        pthread_mutex_lock(&service.capture_lock);
        for(unsigned i=0;i<REC_BUFFER_COUNT;++i)if(service.capture.buffers[i].state==REC_SEALED)sealed_now=1;
        pthread_mutex_unlock(&service.capture_lock);
        int upload_turn=prefer_upload&&sealed_now&&can_capture()&&atomic_load(&service.occupied_tasks)<APP_RECOGNITION_MAX_TASKS;
        for(unsigned offset=0;!upload_turn&&offset<APP_RECOGNITION_MAX_TASKS&&!atomic_load(&service.stop);++offset) {
            unsigned i=(query_cursor+offset)%APP_RECOGNITION_MAX_TASKS;TaskSlot *slot=&service.tasks[i];
            if(slot->used&&slot->needs_query&&!slot->post_inflight&&rec_millis()>=slot->next_query_ms){query_slot(slot);query_cursor=(i+1u)%APP_RECOGNITION_MAX_TASKS;queried=prefer_upload=1;break;}
        }
        if(!queried&&can_capture()&&atomic_load(&service.occupied_tasks)<APP_RECOGNITION_MAX_TASKS) {
            int sealed=0;pthread_mutex_lock(&service.capture_lock);
            for(unsigned i=0;i<REC_BUFFER_COUNT;++i)if(service.capture.buffers[i].state==REC_SEALED)sealed=1;
            pthread_mutex_unlock(&service.capture_lock);
            /* Refresh before every new POST. A revision change discards only
             * genuinely UNSENT data, never rewrites an uncertain upload. */
            if(sealed&&!fetch_config()&&can_capture()&&!atomic_load(&service.stop)) {
                pthread_mutex_lock(&service.capture_lock);RecSegment *segment=rec_capture_take(&service.capture);pthread_mutex_unlock(&service.capture_lock);
                if(segment) {
                    pthread_mutex_lock(&service.lock);int index=reserve_locked(segment);pthread_mutex_unlock(&service.lock);
                    if(index>=0){upload_slot(&service.tasks[index]);prefer_upload=0;}
                    else {release_segment(segment);pthread_mutex_lock(&service.capture_lock);rec_capture_abort(&service.capture,APP_RECOGNITION_BACKPRESSURE,"识别任务已满，部分音频未上传",0);pthread_mutex_unlock(&service.capture_lock);}
                }
            }
        }
        usleep(100000);
    }
    set_listener(0);retire_unsent_and_abandon();
    pthread_mutex_lock(&service.capture_lock);rec_capture_enable(&service.capture,0,"识别运行轮次已停止");pthread_mutex_unlock(&service.capture_lock);
    clean_erasing_buffers();
    return NULL;
}

int app_recognition_init(void) {
    if(service.initialized)return -EALREADY;
    unsigned char random[8];size_t random_bytes=0;
    while(random_bytes<sizeof(random)){ssize_t n=getrandom(random+random_bytes,sizeof(random)-random_bytes,0);if(n<0&&errno==EINTR)continue;if(n<=0)return -EIO;random_bytes+=(size_t)n;}
    char prefix[17];for(unsigned i=0;i<8;++i)snprintf(prefix+i*2,3,"%02x",random[i]);rec_erase(random,sizeof(random));
    int result=rec_capture_init(&service.capture,prefix);if(result)return result;
    result=app_recognition_speech_init();if(result){rec_capture_destroy(&service.capture);return result;}
    atomic_store(&service.stop,0);atomic_store(&service.requested_enabled,0);atomic_store(&service.runtime_active,0);atomic_store(&service.invalidated,0);
    atomic_store(&service.cancel_epoch,1);atomic_store(&service.binding_generation,1);atomic_store(&service.active_tasks,0);atomic_store(&service.occupied_tasks,0);
    atomic_store(&service.cooldown_seconds,REC_DEFAULT_COOLDOWN_SECONDS);
    atomic_store(&service.enable_after_ms32,0);
    service.capture.work_epoch=1;
    service.speech_capture_reserved=0;
    service.snapshot.monthly_limit=service.snapshot.used=service.snapshot.remaining=-1;
    service.snapshot.state=APP_RECOGNITION_OFF;service.snapshot.cooldown_seconds=REC_DEFAULT_COOLDOWN_SECONDS;
    service.snapshot.revision=1;service.display_slot=-1;service.initialized=1;return 0;
}
int app_recognition_runtime_start(const AppRecognitionRuntimeConfig *config) {
    if(!service.initialized||!config||!config->device_id||!config->mqtt_token||!config->mqtt_token[0]||!config->ca_file)return -EINVAL;
    if(service.running)return -EBUSY;
    if(!rec_id_valid(config->device_id)||strlen(config->mqtt_token)>=sizeof(service.credentials.token)||
       strlen(config->ca_file)>=sizeof(service.credentials.ca_file)||
       (config->server&&strlen(config->server)>=sizeof(service.credentials.server)))return -E2BIG;
    int same=!atomic_load(&service.invalidated)&&!strcmp(service.retained_device,config->device_id)&&service.retained_binding==config->binding_epoch;
    /* Preferences may be restored before the first authenticated runtime.
     * Preserve that choice once; a later identity/binding change clears it. */
    int first=!atomic_load(&service.invalidated)&&!service.retained_device[0]&&!service.retained_binding;
    pthread_mutex_lock(&service.lock);
    if(!same){uint64_t revision=service.snapshot.revision+1;rec_erase(service.tasks,sizeof(service.tasks));rec_erase(&service.snapshot,sizeof(service.snapshot));service.snapshot.revision=revision;service.snapshot.monthly_limit=service.snapshot.used=service.snapshot.remaining=-1;service.display_slot=-1;if(!first)atomic_store(&service.requested_enabled,0);atomic_store(&service.active_tasks,0);atomic_store(&service.occupied_tasks,0);atomic_fetch_add(&service.binding_generation,1);}
    snprintf(service.retained_device,sizeof(service.retained_device),"%s",config->device_id);service.retained_binding=config->binding_epoch;
    memset(&service.credentials,0,sizeof(service.credentials));
    snprintf(service.credentials.server,sizeof(service.credentials.server),"%s",config->server?config->server:"");
    snprintf(service.credentials.device_id,sizeof(service.credentials.device_id),"%s",config->device_id);
    snprintf(service.credentials.token,sizeof(service.credentials.token),"%s",config->mqtt_token);
    snprintf(service.credentials.ca_file,sizeof(service.credentials.ca_file),"%s",config->ca_file);service.credentials.binding_epoch=config->binding_epoch;
    memset(&service.config,0,sizeof(service.config));service.blocked=0;
    service.snapshot.runtime_active=service.snapshot.bound=1;service.snapshot.configured=service.credentials.server[0]!=0;
    service.snapshot.binding_epoch=config->binding_epoch;service.snapshot.config_valid=service.snapshot.effective_enabled=0;
    snprintf(service.snapshot.device_hint,sizeof(service.snapshot.device_hint),"****%.8s",strlen(config->device_id)>8?config->device_id+strlen(config->device_id)-8:config->device_id);
    snprintf(service.snapshot.error,sizeof(service.snapshot.error),"%s",service.credentials.server[0]?"":"识别服务未配置");++service.snapshot.revision;
    pthread_mutex_unlock(&service.lock);
    atomic_store(&service.stop,0);atomic_store(&service.invalidated,0);atomic_store(&service.runtime_active,1);
    atomic_store(&service.enable_after_ms32,(uint32_t)(rec_millis()+1u));
    atomic_store(&service.refresh_requested,1);atomic_store(&service.query_requested,4u);
    (void)app_recognition_speech_runtime_start(config);
    app_recognition_speech_monitor(atomic_load(&service.requested_enabled));
    int result=pthread_create(&service.worker,NULL,recognition_worker,NULL);
    if(result){atomic_store(&service.runtime_active,0);app_recognition_speech_runtime_stop();rec_erase(&service.credentials,sizeof(service.credentials));return -result;}
    service.running=1;return 0;
}
void app_recognition_invalidate_binding(void) {
    atomic_store(&service.invalidated,1);atomic_store(&service.requested_enabled,0);atomic_store(&service.runtime_active,0);
    app_recognition_speech_monitor(0);
    atomic_fetch_add(&service.binding_generation,1);atomic_fetch_add(&service.cancel_epoch,1);atomic_store(&service.stop,1);
}
void app_recognition_runtime_stop(int unbound) {
    if(!service.initialized)return;
    if(unbound)app_recognition_invalidate_binding();
    atomic_store(&service.runtime_active,0);atomic_store(&service.stop,1);atomic_fetch_add(&service.cancel_epoch,1);
    app_recognition_speech_runtime_stop();
    if(service.running){pthread_join(service.worker,NULL);service.running=0;}
    pthread_mutex_lock(&service.lock);rec_erase(&service.credentials,sizeof(service.credentials));service.snapshot.runtime_active=0;service.snapshot.enabled=0;
    if(unbound){rec_erase(service.tasks,sizeof(service.tasks));service.display_slot=-1;service.retained_device[0]=0;service.retained_binding=0;service.snapshot.bound=0;atomic_store(&service.active_tasks,0);atomic_store(&service.occupied_tasks,0);}
    ++service.snapshot.revision;pthread_mutex_unlock(&service.lock);
    pthread_mutex_lock(&service.notify_lock);rec_erase(service.notices,sizeof(service.notices));service.notice_head=service.notice_count=0;pthread_mutex_unlock(&service.notify_lock);
}
void app_recognition_shutdown(void) {
    if(!service.initialized)return;
    app_recognition_runtime_stop(1);app_recognition_speech_shutdown();
    /* Snapshot takes these locks in this same order. Do not destroy capture
     * underneath a UI snapshot after the media/HTTP workers have stopped. */
    pthread_mutex_lock(&service.capture_lock);pthread_mutex_lock(&service.lock);
    rec_capture_destroy(&service.capture);rec_erase(service.tasks,sizeof(service.tasks));rec_erase(&service.snapshot,sizeof(service.snapshot));service.initialized=0;
    pthread_mutex_unlock(&service.lock);pthread_mutex_unlock(&service.capture_lock);
}
int app_recognition_set_enabled(int enabled) {
    if(!service.initialized)return -ENODEV;
    if(enabled!=0&&enabled!=1)return -EINVAL;
    if(enabled&&atomic_load(&service.invalidated))return -ENETDOWN;
    if(enabled&&atomic_load(&service.requested_enabled))return 0;
    if(enabled)atomic_store(&service.enable_after_ms32,(uint32_t)(rec_millis()+1u));
    atomic_store(&service.requested_enabled,enabled);
    app_recognition_speech_monitor(enabled);
    if(!enabled)atomic_fetch_add(&service.cancel_epoch,1);
    else atomic_store(&service.refresh_requested,1);
    return 0;
}
int app_recognition_set_cooldown(unsigned seconds) {
    if(!service.initialized)return -ENODEV;
    pthread_mutex_lock(&service.capture_lock);
    int result=rec_capture_set_cooldown(&service.capture,seconds);
    if(!result)atomic_store(&service.cooldown_seconds,seconds);
    pthread_mutex_unlock(&service.capture_lock);
    if(!result){pthread_mutex_lock(&service.lock);service.snapshot.cooldown_seconds=seconds;++service.snapshot.revision;pthread_mutex_unlock(&service.lock);}
    return result;
}
/* An audible prompt must not race the last frames or a sealed upload. The
 * speaker worker owns this short reservation until hardware tail completion;
 * all PCM observers and capture mutations use the same capture mutex. */
int app_recognition_speech_reserve_capture(void) {
    if(!service.initialized)return -ENODEV;
    pthread_mutex_lock(&service.capture_lock);
    int result=0;
    if(!atomic_load(&service.requested_enabled)||!atomic_load(&service.runtime_active)||
       atomic_load(&service.stop)||atomic_load(&service.invalidated))result=-ECANCELED;
    else if(service.speech_capture_reserved||service.capture.event_active)result=-EAGAIN;
    for(unsigned i=0;!result&&i<REC_BUFFER_COUNT;++i)
        if(service.capture.buffers[i].state!=REC_FREE)result=-EAGAIN;
    if(!result){service.speech_capture_reserved=1;rec_capture_abort(&service.capture,APP_RECOGNITION_SUSPENDED,"正在播报，声音监测已暂停",1);}
    pthread_mutex_unlock(&service.capture_lock);return result;
}
void app_recognition_speech_release_capture(void) {
    if(!service.initialized)return;
    pthread_mutex_lock(&service.capture_lock);
    if(service.speech_capture_reserved) {
        service.speech_capture_reserved=0;
        int enabled=atomic_load(&service.requested_enabled)&&atomic_load(&service.runtime_active)&&!atomic_load(&service.invalidated);
        rec_capture_abort(&service.capture,enabled?APP_RECOGNITION_WARMUP:APP_RECOGNITION_OFF,
            enabled?"正在准备声音监测":"声音监测已关闭",1);
    }
    pthread_mutex_unlock(&service.capture_lock);
}
void app_recognition_refresh(void){atomic_store(&service.refresh_requested,1);}
int app_recognition_snapshot(AppRecognitionSnapshot *out) {
    if(!out)return -EINVAL;
    /* HTTP may block for seconds. Read sample-based progress directly instead
     * of depending on the serial worker's last reflect_capture() publication.
     * No caller holds service.lock while acquiring capture_lock. */
    pthread_mutex_lock(&service.capture_lock);pthread_mutex_lock(&service.lock);
    /* A failed optional-service init must remain distinguishable from a valid
     * initialized service whose local listening switch is simply OFF. */
    if(!service.initialized){pthread_mutex_unlock(&service.lock);pthread_mutex_unlock(&service.capture_lock);return -ENODEV;}
    *out=service.snapshot;out->revision+=atomic_load(&service.cancel_epoch)+atomic_load(&service.binding_generation);out->requested_enabled=atomic_load(&service.requested_enabled);
    out->cooldown_seconds=atomic_load(&service.cooldown_seconds);
    out->runtime_active=atomic_load(&service.runtime_active);out->active_tasks=atomic_load(&service.active_tasks);
    out->task_count=0;out->has_current_task=0;memset(&out->current_task,0,sizeof(out->current_task));
    for(unsigned i=0;i<APP_RECOGNITION_MAX_TASKS;++i)if(service.tasks[i].used) {
        AppRecognitionTaskSummary *summary=&out->tasks[out->task_count++];AppRecognitionTask *task=&service.tasks[i].task;
        snprintf(summary->request_id,sizeof(summary->request_id),"%s",task->request_id);snprintf(summary->event_id,sizeof(summary->event_id),"%s",task->event_id);
        snprintf(summary->status,sizeof(summary->status),"%s",task->status);summary->segment_index=task->segment_index;summary->status_revision=task->status_revision;
        summary->submission=task->submission;summary->terminal=task->terminal;
    }
    if(service.display_slot>=0&&service.tasks[service.display_slot].used){out->has_current_task=1;out->current_task=service.tasks[service.display_slot].task;}
    rec_capture_snapshot(&service.capture,out);
    out->enabled=out->enabled&&service.capture.enabled&&out->runtime_active&&out->requested_enabled;
    if(!out->requested_enabled){out->enabled=0;out->state=APP_RECOGNITION_OFF;out->preroll_ms=out->event_ms=out->cooldown_remaining_ms=0;out->event_id[0]=out->trigger[0]=0;snprintf(out->status,sizeof(out->status),"监听已停止");}
    if(atomic_load(&service.invalidated)){out->bound=out->enabled=out->effective_enabled=0;out->task_count=out->has_current_task=0;memset(&out->current_task,0,sizeof(out->current_task));memset(out->tasks,0,sizeof(out->tasks));out->event_id[0]=0;out->trigger[0]=0;out->preroll_ms=out->event_ms=0;snprintf(out->error,sizeof(out->error),"设备身份已失效，旧识别数据已隔离");}
    pthread_mutex_unlock(&service.lock);pthread_mutex_unlock(&service.capture_lock);
    app_recognition_speech_snapshot(out);return 0;
}
void app_recognition_notify(const char *type,const struct cJSON *payload) {
    if(!type||!atomic_load(&service.runtime_active)||atomic_load(&service.invalidated))return;
    if(!strcmp(type,"recognition_config_changed")){atomic_store(&service.refresh_requested,1);return;}
    if(strcmp(type,"recognition_result")||!payload)return;
    if(pthread_mutex_trylock(&service.notify_lock)){atomic_fetch_or(&service.query_requested,1u);return;}
    if(service.notice_count==NOTIFY_SLOTS){atomic_fetch_or(&service.query_requested,1u);pthread_mutex_unlock(&service.notify_lock);return;}
    Notice *notice=&service.notices[(service.notice_head+service.notice_count)%NOTIFY_SLOTS];
    if(!cJSON_PrintPreallocated((cJSON *)payload,notice->json,sizeof(notice->json),0)||strlen(notice->json)>APP_RECOGNITION_MQTT_JSON_MAX){rec_erase(notice,sizeof(*notice));atomic_fetch_or(&service.query_requested,1u);}
    else {notice->bytes=strlen(notice->json);notice->binding=atomic_load(&service.binding_generation);++service.notice_count;}
    pthread_mutex_unlock(&service.notify_lock);
}
void app_recognition_notify_overflow(void){if(atomic_load(&service.runtime_active))atomic_fetch_or(&service.query_requested,1u);}
