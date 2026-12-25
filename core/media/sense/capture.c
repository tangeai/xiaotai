/* SPDX-License-Identifier: MIT
 * Sample-indexed RAM recorder. Caller owns serialization; this never blocks on
 * network/hardware and never retains the producer's borrowed frame pointer. */
#include "capture.h"
#include "xiaotai/port/mem.h"
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static void segment_clear(RecSegment *segment) {
    int16_t *pcm=segment->pcm;
    if(pcm&&segment->samples)rec_erase(pcm,segment->samples*sizeof(*pcm));
    memset(segment,0,sizeof(*segment));segment->pcm=pcm;
}
static int free_buffer(RecCapture *capture) {
    for(unsigned i=0;i<REC_BUFFER_COUNT;++i)if(capture->buffers[i].state==REC_FREE)return (int)i;
    return -1;
}
static void init_segment(RecCapture *capture,int index,uint64_t first) {
    RecSegment *segment=&capture->buffers[index];segment_clear(segment);
    segment->state=REC_FILLING;segment->sample_start=segment->sample_end=first;
    segment->config_revision=capture->revision;segment->capture_epoch=capture->capture_epoch;
    segment->work_epoch=capture->work_epoch;
    segment->segment_index=capture->next_segment++;
    snprintf(segment->event_id,sizeof(segment->event_id),"%s",capture->event_id);
    snprintf(segment->request_id,sizeof(segment->request_id),"r_%.16s_%llu_%u",capture->prefix,
             (unsigned long long)capture->next_event,segment->segment_index);
    capture->current=index;
}
int rec_capture_init(RecCapture *capture,const char *prefix) {
    if(!capture||!prefix||strlen(prefix)>16)return -EINVAL;
    memset(capture,0,sizeof(*capture));capture->current=-1;
    snprintf(capture->prefix,sizeof(capture->prefix),"%s",prefix);
    capture->ring=xiaotai_mem_calloc(XIAOTAI_MEM_BULK,REC_PREROLL_SAMPLES,sizeof(int16_t));
    if(!capture->ring)goto no_memory;
    capture->preroll=xiaotai_mem_calloc(XIAOTAI_MEM_BULK,REC_PREROLL_SAMPLES,sizeof(int16_t));
    if(!capture->preroll)goto no_memory;
    for(unsigned i=0;i<REC_BUFFER_COUNT;++i) {
        capture->buffers[i].pcm=xiaotai_mem_calloc(XIAOTAI_MEM_BULK,REC_CAP_MAX,sizeof(int16_t));
        if(!capture->buffers[i].pcm)goto no_memory;
    }
    capture->state=XT_CAPTURE_OFF;capture->cooldown_seconds=REC_DEFAULT_COOLDOWN_SECONDS;return 0;
no_memory:
    rec_capture_destroy(capture);
    return -ENOMEM;
}
static void release_samples(int16_t *pcm,size_t samples)
{
    if(!pcm)return;
    rec_erase(pcm,samples*sizeof(*pcm));
    xiaotai_mem_free(pcm);
}
void rec_capture_destroy(RecCapture *capture) {
    if(!capture)return;
    release_samples(capture->ring,REC_PREROLL_SAMPLES);
    release_samples(capture->preroll,REC_PREROLL_SAMPLES);
    for(unsigned i=0;i<REC_BUFFER_COUNT;++i)release_samples(capture->buffers[i].pcm,REC_CAP_MAX);
    memset(capture,0,sizeof(*capture));capture->current=-1;
}
void rec_capture_abort(RecCapture *capture,xt_capture_state_t state,const char *reason,int clear_ring) {
    if(capture->event_active) {
        uint64_t target=capture->event_finishing?capture->event_end:capture->ring_end;
        if(target>capture->event_next)capture->dropped_samples+=target-capture->event_next;
    }
    for(unsigned i=0;i<REC_BUFFER_COUNT;++i)if(capture->buffers[i].state==REC_FILLING||capture->buffers[i].state==REC_SEALED){capture->dropped_samples+=capture->buffers[i].samples;capture->buffers[i].state=REC_ERASING;}
    capture->current=-1;capture->event_active=capture->event_finishing=0;capture->sound_samples=0;
    capture->state=state;
    snprintf(capture->reason,sizeof(capture->reason),"%s",reason?reason:"");
    if(capture->preroll)rec_erase(capture->preroll,REC_PREROLL_SAMPLES*2u);
    capture->preroll_start=capture->preroll_end=0;
    if(clear_ring) {
        if(capture->ring)rec_erase(capture->ring,REC_PREROLL_SAMPLES*2u);
        capture->ring_count=capture->ring_head=0;capture->ring_start=capture->ring_end=0;
        capture->have_sequence=0;capture->expected_next=capture->last_frame_ns=0;
        capture->capture_epoch=0;memset(&capture->last,0,sizeof(capture->last));
    }
}
void rec_capture_configure(RecCapture *capture,unsigned cap_samples,uint64_t revision) {
    if(!capture)return;
    if(cap_samples<2u*REC_RATE||cap_samples>REC_CAP_MAX||!revision) {
        rec_capture_abort(capture,XT_CAPTURE_SUSPENDED,"识别配置限制不兼容",1);
        capture->cap_samples=0;capture->revision=revision;return;
    }
    if(capture->cap_samples!=cap_samples||capture->revision!=revision)
        rec_capture_abort(capture,capture->enabled?XT_CAPTURE_WARMUP:XT_CAPTURE_OFF,"配置已变化，未提交录音已丢弃",1);
    capture->cap_samples=cap_samples;capture->revision=revision;
}
void rec_capture_enable(RecCapture *capture,int enabled,const char *reason) {
    if(!capture)return;
    if(!enabled) {
        if(capture->enabled||capture->ring_count||capture->event_active)
            rec_capture_abort(capture,XT_CAPTURE_OFF,reason?reason:"监听已停止，未提交录音已丢弃",1);
        else {capture->state=XT_CAPTURE_OFF;snprintf(capture->reason,sizeof(capture->reason),"%s",reason?reason:"监听已停止");}
        capture->enabled=0;capture->cooldown_until_ns=0;return;
    }
    if(!capture->enabled){capture->enabled=1;capture->state=XT_CAPTURE_WARMUP;snprintf(capture->reason,sizeof(capture->reason),"正在等待有效麦克风与检测");}
}
int rec_capture_set_cooldown(RecCapture *capture,unsigned seconds) {
    if(!capture||(seconds!=30u&&seconds!=60u&&seconds!=120u))return -EINVAL;
    capture->cooldown_seconds=seconds;return 0;
}
static void ring_write(RecCapture *capture,const SensePcmFrame *frame) {
    unsigned count=frame->sample_count,first=REC_PREROLL_SAMPLES-capture->ring_head;
    if(first>count)first=count;
    memcpy(capture->ring+capture->ring_head,frame->pcm,first*sizeof(*frame->pcm));
    if(first<count)memcpy(capture->ring,frame->pcm+first,(count-first)*sizeof(*frame->pcm));
    capture->ring_head=(capture->ring_head+count)%REC_PREROLL_SAMPLES;
    capture->ring_count+=count;
    if(capture->ring_count>REC_PREROLL_SAMPLES)capture->ring_count=REC_PREROLL_SAMPLES;
    capture->ring_end=frame->sample_start+frame->sample_count;
    capture->ring_start=capture->ring_end-capture->ring_count;
}
static void begin_event(RecCapture *capture) {
    if(capture->ring_start>UINT64_MAX-REC_EVENT_MAX_SAMPLES) {
        rec_capture_abort(capture,XT_CAPTURE_ERROR,"采样序号无效，录音未提交",1);return;
    }
    capture->event_active=1;capture->event_finishing=0;
    capture->event_start=capture->event_next=capture->ring_start;
    capture->event_end=capture->ring_end+REC_POSTROLL_SAMPLES;
    capture->event_limit=capture->event_start+REC_EVENT_MAX_SAMPLES;
    capture->sound_samples=0;
    /* Also arm the deadline now: a discontinuity/configuration change after a
     * prefix was submitted must not produce an immediate duplicate event. */
    uint64_t interval=((uint64_t)capture->cooldown_seconds+REC_POSTROLL_SAMPLES/REC_RATE)*UINT64_C(1000000000);
    capture->cooldown_until_ns=capture->frame_ns>UINT64_MAX-interval?UINT64_MAX:capture->frame_ns+interval;
    capture->preroll_end=capture->ring_end;capture->preroll_start=capture->ring_start;
    capture->next_segment=1;
    snprintf(capture->event_id,sizeof(capture->event_id),"e_%s_%llu",capture->prefix,(unsigned long long)++capture->next_event);
    snprintf(capture->trigger,sizeof(capture->trigger),"%s",capture->last.aed_loud?"aed_loud":"aed_sound");
    unsigned start=(capture->ring_head+REC_PREROLL_SAMPLES-capture->ring_count)%REC_PREROLL_SAMPLES;
    unsigned first=REC_PREROLL_SAMPLES-start;if(first>capture->ring_count)first=capture->ring_count;
    memcpy(capture->preroll,capture->ring+start,first*2u);
    if(first<capture->ring_count)memcpy(capture->preroll+first,capture->ring,(capture->ring_count-first)*2u);
    capture->state=XT_CAPTURE_CAPTURING;capture->reason[0]=0;
}
static int sound_confirmed_frame(const SensePcmFrame *frame) {
    return frame->activity==SENSE_ACTIVITY_SOUND && !frame->aed_error &&
        isfinite(frame->rms_dbfs) && frame->rms_dbfs>=REC_SOUND_MIN_DBFS;
}
static void extend_event(RecCapture *capture) {
    uint64_t end=capture->ring_end>capture->event_limit-REC_QUIET_TAIL_SAMPLES?
        capture->event_limit:capture->ring_end+REC_QUIET_TAIL_SAMPLES;
    if(end<=capture->event_end)return;
    uint64_t extra=(end-capture->event_end)*UINT64_C(1000000000)/REC_RATE;
    capture->cooldown_until_ns=capture->cooldown_until_ns>UINT64_MAX-extra?
        UINT64_MAX:capture->cooldown_until_ns+extra;
    capture->event_end=end;
}
void rec_capture_pump(RecCapture *capture) {
    if(!capture||!capture->enabled||!capture->event_active||!capture->cap_samples)return;
    uint64_t target=capture->ring_end<capture->event_end?capture->ring_end:capture->event_end;
    for(;;) {
        if(capture->event_next>=target) {
            if(capture->event_finishing) {
                if(capture->current<0||capture->buffers[capture->current].samples<REC_RATE) {
                    rec_capture_abort(capture,XT_CAPTURE_ERROR,"末段不足1秒，录音未提交",0);return;
                }
                capture->buffers[capture->current].state=REC_SEALED;capture->current=-1;
                capture->event_active=capture->event_finishing=0;
                capture->state=XT_CAPTURE_COOLDOWN;snprintf(capture->reason,sizeof(capture->reason),"检测冷却中");
                rec_erase(capture->preroll,REC_PREROLL_SAMPLES*2u);capture->preroll_start=capture->preroll_end=0;
            }
            return;
        }
        uint64_t pending_live=capture->event_next>capture->preroll_end?capture->event_next:capture->preroll_end;
        if(pending_live<capture->ring_start&&pending_live<target) {
            ++capture->gaps;rec_capture_abort(capture,XT_CAPTURE_BACKPRESSURE,"识别积压，部分音频未上传",0);return;
        }
        if(capture->current<0) {
            int index=free_buffer(capture);
            if(index<0)return; /* Existing ring/pre-snapshot bounds the wait. */
            init_segment(capture,index,capture->event_next);
        }
        RecSegment *segment=&capture->buffers[capture->current];
        if(segment->samples==capture->cap_samples) {
            int next=free_buffer(capture);
            if(next<0)return;
            init_segment(capture,next,segment->sample_end-REC_RATE);
            RecSegment *successor=&capture->buffers[next];
            memcpy(successor->pcm,segment->pcm+segment->samples-REC_RATE,REC_RATE*2u);
            successor->samples=REC_RATE;successor->sample_end=segment->sample_end;
            segment->samples-=REC_RATE;segment->sample_end-=REC_RATE;segment->state=REC_SEALED;
            rec_erase(segment->pcm+segment->samples,REC_RATE*sizeof(*segment->pcm));
            /* Yield after sealing: the serial HTTP worker can consume this
             * immutable prefix while the next real PCM frame keeps arriving. */
            return;
        }
        size_t available=capture->cap_samples-segment->samples;
        uint64_t remain=target-capture->event_next;if(available>remain)available=(size_t)remain;
        const int16_t *source=NULL;
        if(capture->event_next<capture->preroll_end) {
            uint64_t n=capture->preroll_end-capture->event_next;if(available>n)available=(size_t)n;
            source=capture->preroll+(size_t)(capture->event_next-capture->preroll_start);
        } else {
            unsigned start=(capture->ring_head+REC_PREROLL_SAMPLES-capture->ring_count)%REC_PREROLL_SAMPLES;
            unsigned position=(start+(unsigned)(capture->event_next-capture->ring_start))%REC_PREROLL_SAMPLES;
            unsigned contiguous=REC_PREROLL_SAMPLES-position;if(available>contiguous)available=contiguous;
            source=capture->ring+position;
        }
        if(!available)return;
        memcpy(segment->pcm+segment->samples,source,available*2u);
        segment->samples+=available;capture->event_next+=available;segment->sample_end=capture->event_next;
    }
}
void rec_capture_feed(RecCapture *capture,const SensePcmFrame *frame,int admit) {
    if(!capture||!frame||!capture->enabled)return;
    if(!frame->sample_count||frame->state!=SENSE_LISTEN_READY) {
        xt_capture_state_t state=(frame->state==SENSE_LISTEN_BUSINESS||frame->state==SENSE_LISTEN_PLAYBACK||frame->state==SENSE_LISTEN_MUTED)?XT_CAPTURE_SUSPENDED:frame->state==SENSE_LISTEN_ERROR?XT_CAPTURE_ERROR:XT_CAPTURE_WARMUP;
        const char *reason=frame->state==SENSE_LISTEN_BUSINESS?"通话优先，声音识别已暂停":frame->state==SENSE_LISTEN_PLAYBACK?"设备正在播放，识别已暂停":frame->state==SENSE_LISTEN_MUTED?"麦克风已关闭":frame->state==SENSE_LISTEN_ERROR?"麦克风或检测故障":"等待有效音频与检测";
        rec_capture_abort(capture,state,reason,1);capture->last=*frame;return;
    }
    if(frame->sample_count!=SENSE_PCM_SAMPLES||frame->sample_start>UINT64_MAX-frame->sample_count){rec_capture_abort(capture,XT_CAPTURE_ERROR,"采样格式或序号无效",1);return;}
    if(capture->have_sequence&&(capture->capture_epoch!=frame->capture_epoch||capture->expected_next!=frame->sample_start||
       frame->monotonic_ns<=capture->last_frame_ns||frame->monotonic_ns-capture->last_frame_ns>UINT64_C(250000000))) {
        ++capture->gaps;rec_capture_abort(capture,XT_CAPTURE_WARMUP,"音频不连续，旧事件已截断",1);
    }
    capture->have_sequence=1;capture->capture_epoch=frame->capture_epoch;capture->last_frame_ns=capture->frame_ns=frame->monotonic_ns;
    capture->expected_next=frame->sample_start+frame->sample_count;capture->last=*frame;ring_write(capture,frame);
    int sound=sound_confirmed_frame(frame);
    if(!capture->event_active) {
        if(capture->cooldown_until_ns>frame->monotonic_ns) {
            capture->sound_samples=0;
            capture->state=XT_CAPTURE_COOLDOWN;
            snprintf(capture->reason,sizeof(capture->reason),"检测冷却中");return;
        }
        if(sound) {
            if(capture->sound_samples<REC_SOUND_CONFIRM_SAMPLES)
                capture->sound_samples+=frame->sample_count;
        } else capture->sound_samples=0;
        /* No pre-enable audio and no shortened initial clip. The first event
         * waits for a complete, contiguous product preroll in owned RAM. */
        if(capture->ring_count<REC_PREROLL_SAMPLES) {
            capture->state=XT_CAPTURE_WARMUP;
            snprintf(capture->reason,sizeof(capture->reason),"正在准备声音监测");return;
        }
        if(frame->activity!=SENSE_ACTIVITY_UNKNOWN) {
            capture->state=XT_CAPTURE_LISTENING;
            snprintf(capture->reason,sizeof(capture->reason),"监听中，等待声音");
        }
        if(capture->sound_samples>=REC_SOUND_CONFIRM_SAMPLES&&admit&&capture->cap_samples)
            begin_event(capture);
        else if(capture->sound_samples>=REC_SOUND_CONFIRM_SAMPLES&&!admit){capture->state=XT_CAPTURE_BACKPRESSURE;snprintf(capture->reason,sizeof(capture->reason),"识别任务已满，等待已有任务结束");}
    }
    if(capture->event_active&&!capture->event_finishing) {
        capture->state=XT_CAPTURE_CAPTURING;
        if(sound)extend_event(capture);
        if(capture->ring_end>=capture->event_end)capture->event_finishing=1;
    }
    rec_capture_pump(capture);
}
RecSegment *rec_capture_take(RecCapture *capture) {
    if(!capture)return NULL;
    RecSegment *oldest=NULL;
    for(unsigned i=0;i<REC_BUFFER_COUNT;++i)if(capture->buffers[i].state==REC_SEALED&&
       (!oldest||capture->buffers[i].sample_start<oldest->sample_start))oldest=&capture->buffers[i];
    if(oldest)oldest->state=REC_SENDING;
    return oldest;
}
void rec_capture_release(RecCapture *capture,RecSegment *segment) {
    if(!capture||!segment)return;
    for(unsigned i=0;i<REC_BUFFER_COUNT;++i)if(segment==&capture->buffers[i]){segment_clear(segment);return;}
}
void rec_capture_snapshot(const RecCapture *capture,xt_listener_status_t *out) {
    if(!capture||!out)return;
    out->state=capture->state;out->preroll_ms=capture->ring_count*1000u/REC_RATE;
    out->capture_epoch=capture->capture_epoch;out->sample_end=capture->ring_end;
    out->gaps=capture->gaps;out->dropped_samples=capture->dropped_samples;
    out->segment_index=capture->current>=0?capture->buffers[capture->current].segment_index:capture->next_segment;
    uint64_t recorded_end=capture->ring_end<capture->event_end?capture->ring_end:capture->event_end;
    out->event_ms=capture->event_active?(unsigned)((recorded_end-capture->event_start)*1000u/REC_RATE):0;
    out->tail_remaining_ms=capture->event_active&&capture->event_end>capture->ring_end?
        (unsigned)((capture->event_end-capture->ring_end)*1000u/REC_RATE):0;
    out->cooldown_seconds=capture->cooldown_seconds;
    out->cooldown_remaining_ms=!capture->event_active&&capture->enabled&&capture->cooldown_until_ns>capture->frame_ns?
        (unsigned)((capture->cooldown_until_ns-capture->frame_ns+UINT64_C(999999))/UINT64_C(1000000)):0;
    out->rms_dbfs=capture->last.rms_dbfs;out->aed_db=capture->last.aed_db;
    out->aed_event=capture->last.aed_event;out->aed_loud=capture->last.aed_loud;out->detector_error=capture->last.aed_error;
    snprintf(out->trigger,sizeof(out->trigger),"%s",capture->trigger);snprintf(out->event_id,sizeof(out->event_id),"%s",capture->event_id);
    snprintf(out->status,sizeof(out->status),"%s",capture->reason);
    out->pending_segments=0;
    for(unsigned i=0;i<REC_BUFFER_COUNT;++i)if(capture->buffers[i].state==REC_SEALED||capture->buffers[i].state==REC_SENDING||capture->buffers[i].state==REC_RETRY_HELD)++out->pending_segments;
}
