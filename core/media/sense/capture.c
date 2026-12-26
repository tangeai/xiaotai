/* SPDX-License-Identifier: MIT
 * Sample-indexed RAM recorder. Caller owns serialization; this never blocks on
 * network/hardware and never retains the producer's borrowed frame pointer. */
#include "capture.h"
#include "xiaotai/port/mem.h"
#include <errno.h>
#include <math.h>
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

    segment->sequence=capture->next_event;
    capture->current=index;
}
int rec_capture_init(RecCapture *capture, unsigned samples, unsigned holdoff_ms)
{
    if(!capture || samples<2u*REC_RATE || samples>REC_CAP_MAX || holdoff_ms>86400000u)
        return -EINVAL;
    *capture=(RecCapture){.current=-1, .cap_samples=samples, .holdoff_ms=holdoff_ms};
    capture->ring=xiaotai_mem_calloc(XIAOTAI_MEM_BULK,REC_PREROLL_SAMPLES,sizeof(int16_t));
    if(!capture->ring)goto no_memory;
    capture->preroll=xiaotai_mem_calloc(XIAOTAI_MEM_BULK,REC_PREROLL_SAMPLES,sizeof(int16_t));
    if(!capture->preroll)goto no_memory;
    for(unsigned i=0;i<REC_BUFFER_COUNT;++i) {
        capture->buffers[i].pcm=xiaotai_mem_calloc(XIAOTAI_MEM_BULK,samples,sizeof(int16_t));
        if(!capture->buffers[i].pcm)goto no_memory;
    }
    return 0;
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
    for(unsigned i=0;i<REC_BUFFER_COUNT;++i)release_samples(capture->buffers[i].pcm,capture->cap_samples);
    memset(capture,0,sizeof(*capture));capture->current=-1;
}

/* A discontinuity invalidates only a partial fragment. It must not revoke
 * an earlier complete clip that the reader may already be processing. */
void rec_capture_gap(RecCapture *c, bool capacity)
{
    if (!c || !c->ring) return;
    uint64_t target=c->ring_end<c->event_end?c->ring_end:c->event_end;
    if (capacity && c->event_active && target>c->event_next)
        c->dropped_samples=rec_add(c->dropped_samples,target-c->event_next);
    if (c->current>=0) {
        RecSegment *s=&c->buffers[c->current];
        if (capacity) c->dropped_samples=rec_add(c->dropped_samples,s->samples);
        segment_clear(s);
    }
    c->current=-1;
    c->event_active=c->event_finishing=false;
    c->ring_head=c->ring_count=c->sound_samples=0;
    c->ring_start=c->ring_end=c->preroll_start=c->preroll_end=0;
    rec_erase(c->ring,REC_PREROLL_SAMPLES*sizeof(int16_t));
    rec_erase(c->preroll,REC_PREROLL_SAMPLES*sizeof(int16_t));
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
    if(capture->ring_start>UINT64_MAX-REC_EVENT_MAX_SAMPLES || capture->next_event==UINT64_MAX)return;
    capture->event_active=1;capture->event_finishing=0;
    capture->event_start=capture->event_next=capture->ring_start;
    capture->event_end=capture->ring_end+REC_POSTROLL_SAMPLES;
    capture->event_limit=capture->event_start+REC_EVENT_MAX_SAMPLES;
    capture->sound_samples=0;
    /* Also arm the deadline now: a discontinuity/configuration change after a
     * prefix was submitted must not produce an immediate duplicate event. */
    uint64_t interval=((uint64_t)capture->holdoff_ms+1000u*REC_POSTROLL_SAMPLES/REC_RATE)*UINT64_C(1000000);
    capture->cooldown_until_ns=rec_add(capture->frame_ns,interval);
    capture->preroll_end=capture->ring_end;capture->preroll_start=capture->ring_start;
    ++capture->next_event;
    unsigned start=(capture->ring_head+REC_PREROLL_SAMPLES-capture->ring_count)%REC_PREROLL_SAMPLES;
    unsigned first=REC_PREROLL_SAMPLES-start;if(first>capture->ring_count)first=capture->ring_count;
    memcpy(capture->preroll,capture->ring+start,first*2u);
    if(first<capture->ring_count)memcpy(capture->preroll+first,capture->ring,(capture->ring_count-first)*2u);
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
    if(!capture||!capture->event_active||!capture->cap_samples)return;
    uint64_t target=capture->ring_end<capture->event_end?capture->ring_end:capture->event_end;
    for(;;) {
        if(capture->event_next>=target) {
            if(capture->event_finishing) {
                if(capture->current<0||capture->buffers[capture->current].samples<REC_RATE) {
                    rec_capture_gap(capture,true);return;
                }
                capture->buffers[capture->current].state=REC_SEALED;capture->current=-1;
                capture->event_active=capture->event_finishing=0;
                rec_erase(capture->preroll,REC_PREROLL_SAMPLES*2u);capture->preroll_start=capture->preroll_end=0;
            }
            return;
        }
        uint64_t pending_live=capture->event_next>capture->preroll_end?capture->event_next:capture->preroll_end;
        if(pending_live<capture->ring_start&&pending_live<target) {
            rec_capture_gap(capture,true);return;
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
            /* Yield after sealing: the consumer can consume this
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

void rec_capture_feed(RecCapture *c,const SensePcmFrame *frame)
{
    if (!c || !c->ring || !frame) return;
    if (frame->sample_count!=SENSE_PCM_SAMPLES || frame->state!=SENSE_LISTEN_READY ||
        frame->sample_start>UINT64_MAX-frame->sample_count) {
        rec_capture_gap(c,false);
        return;
    }
    c->frame_ns=frame->monotonic_ns;
    ring_write(c,frame);
    bool sound=sound_confirmed_frame(frame);
    if (!c->event_active) {
        if (c->cooldown_until_ns>frame->monotonic_ns || !sound) {
            c->sound_samples=0;
            return;
        }
        if (c->sound_samples<REC_SOUND_CONFIRM_SAMPLES) c->sound_samples+=frame->sample_count;
        if (c->ring_count<REC_PREROLL_SAMPLES || c->sound_samples<REC_SOUND_CONFIRM_SAMPLES) return;
        begin_event(c);
    }
    if (c->event_active && !c->event_finishing) {
        if (sound) extend_event(c);
        if (c->ring_end>=c->event_end) c->event_finishing=true;
    }
    rec_capture_pump(c);
}
RecSegment *rec_capture_take(RecCapture *capture) {
    if(!capture)return NULL;
    RecSegment *oldest=NULL;
    for(unsigned i=0;i<REC_BUFFER_COUNT;++i)if(capture->buffers[i].state==REC_SEALED&&
       (!oldest||capture->buffers[i].sample_start<oldest->sample_start))oldest=&capture->buffers[i];
    if(oldest)oldest->state=REC_LENT;
    return oldest;
}
void rec_capture_release(RecCapture *capture,RecSegment *segment) {
    if(!capture||!segment)return;
    for(unsigned i=0;i<REC_BUFFER_COUNT;++i)if(segment==&capture->buffers[i]){segment_clear(segment);return;}
}
