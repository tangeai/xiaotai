// SPDX-License-Identifier: MIT
/* The framework owner decides consent, retries and display order. Media
 * owns PCM storage and the network worker only borrows an immutable clip. */
#include "internal.h"
#include "recognition.h"
#include "xiaotai/analysis_service.h"
#include "xiaotai/port/mem.h"

typedef struct {
    AppRecognitionTask task;
    xt_clip_t held;
    bool poll,retry;
    unsigned posts,missing;
    int64_t due;
} Slot;
static struct {
    AppRecognitionSnapshot view;
    XtAnalysisConfig policy;
    Slot slots[APP_RECOGNITION_MAX_TASKS];
    unsigned latest,selected;
    bool visible,refresh,forget,permit_speech,playing;
    int64_t refresh_at,gate_since,publish_at,play_timeout;
    uint32_t request,active,speech_generation;
    XtAnalysisOp op;
    unsigned pending,speech_token,token;
    char spoken[8][65];
    unsigned spoken_count;
} rec;

const AppRecognitionSnapshot *recognition_view(void) { return &rec.view; }
bool recognition_pending(void) { return rec.request!=0; }
static void changed(void) { ++rec.view.revision; }
static void error_text(const char *message)
{
    COPY(rec.view.error,message);
    changed();
}
static void cancel_speech(void)
{
    rec.pending=0;
    ++rec.token;
    rec.playing=false;
    rec.view.speech_playing=0;
    if (rec.request && rec.op==XT_ANALYSIS_SPEECH) xt_analysis_cancel();
    xt_listener_silence();
    changed();
}
static void release(Slot *slot)
{
    if (slot->held.ticket) xt_listener_release(&slot->held);
    slot->retry=false;
}
static void clear_tasks(void)
{
    for (unsigned i=0;i<APP_RECOGNITION_MAX_TASKS;++i) release(&rec.slots[i]);
    uint64_t revision=rec.view.revision;
    bool visible=rec.visible;
    xiaotai_identity_wipe(&rec,sizeof(rec));
    rec.visible=visible;
    rec.view.revision=revision+1;
    rec.view.cooldown_seconds=terminal.cooldown;
}
void recognition_init(void) { clear_tasks(); }
void recognition_wipe(void) { clear_tasks(); rec.visible=false; }
void recognition_reset(void)
{
    cancel_speech();
    rec.forget=true;
    if (rec.request) xt_analysis_cancel();
    else clear_tasks();
}
void recognition_refresh(void)
{
    rec.refresh=true;
    rec.refresh_at=0;
    for (unsigned i=0;i<APP_RECOGNITION_MAX_TASKS;++i)
        if (rec.slots[i].poll) rec.slots[i].due=0;
}
static bool playable(const AppRecognitionResult *r)
{
    return r->speech_ready && !strcmp(r->status,"succeeded") && strcmp(r->output_mode,"text") && r->item_id[0];
}
static void offer(bool replay)
{
    const AppRecognitionTask *task=&rec.slots[rec.latest].task;
    rec.view.speech_available=0;
    for (unsigned i=0;i<task->result_count;++i) {
        const AppRecognitionResult *r=&task->results[i];
        if (!playable(r)) continue;
        rec.view.speech_available=1;
        bool seen=false;
        for (unsigned j=0;j<rec.spoken_count;++j) if (!strcmp(rec.spoken[j],r->item_id)) seen=true;
        if (!seen && rec.spoken_count<8) {
            COPY(rec.spoken[rec.spoken_count],r->item_id);
            ++rec.spoken_count;
        }
        if (rec.permit_speech && (replay || (!seen && task->created_mono_ms>(uint64_t)rec.gate_since)))
            rec.pending|=1u<<i;
    }
}
void recognition_command(const AppUiRequest *q)
{
    Terminal *t=&terminal;
    switch (q->action) {
    case APP_UI_ACT_SOUND:
        if (q->value && !t->config.sound_monitor) { error_text("声音检测不可用"); return; }
        t->listen_requested=!!q->value;
        if (t->listen_requested) recognition_refresh();
        else {
            cancel_speech();
            if (rec.request && rec.op==XT_ANALYSIS_SUBMIT) xt_analysis_cancel();
        }
        preferences_change();
        break;
    case APP_UI_ACT_SPEECH:
        t->speech_enabled=!!q->value;
        if (!q->value) cancel_speech();
        preferences_change();
        break;
    case APP_UI_ACT_COOLDOWN:
        if (q->value!=30 && q->value!=60 && q->value!=120) return;
        t->cooldown=(unsigned)q->value;
        preferences_change();
        break;
    case APP_UI_ACT_RECOGNITION_PAGE:
        if (rec.visible==!!q->value) return;
        rec.visible=!!q->value;
        if (rec.visible) recognition_refresh();
        else cancel_speech();
        break;
    case APP_UI_ACT_RECOGNITION_REFRESH: recognition_refresh(); break;
    case APP_UI_ACT_REPLAY: if (rec.permit_speech) offer(true); break;
    case APP_UI_ACT_STOP_SPEECH: cancel_speech(); break;
    default: return;
    }
    changed();
}
static void tasks(void)
{
    AppRecognitionSnapshot *v=&rec.view;
    v->active_tasks=v->task_count=0;
    for (unsigned i=0;i<APP_RECOGNITION_MAX_TASKS;++i) {
        const Slot *slot=&rec.slots[i];
        const AppRecognitionTask *task=&slot->task;
        if (!task->request_id[0]) continue;
        AppRecognitionTaskSummary *q=&v->tasks[v->task_count++];
        COPY(q->request_id,task->request_id);
        COPY(q->event_id,task->event_id);
        COPY(q->status,task->status);
        q->segment_index=task->segment_index;
        q->status_revision=task->status_revision;
        q->submission=task->submission;
        q->terminal=task->terminal;
        if (!task->terminal) ++v->active_tasks;
    }
    v->has_current_task=v->task_count>0;
    if (v->has_current_task) v->current_task=rec.slots[rec.latest].task;
    changed();
}
static void policy(const XtAnalysisEvent *e)
{
    AppRecognitionSnapshot *v=&rec.view;
    rec.refresh_at=terminal.now+(e->error?15000:60000);
    v->configured=e->error!=-ENOTSUP;
    if (e->error || !e->config.valid || e->config.scheme_count>8 ||
        (v->config_valid && e->config.revision<v->config_revision)) {
        v->effective_enabled=v->config_valid=0;
        error_text(e->message[0]?e->message:"未能确认识别配置");
        return;
    }
    rec.policy=e->config;
    const XtAnalysisConfig *c=&rec.policy;
    v->config_revision=c->revision;
    v->config_valid=c->valid;
    v->cap_samples=c->cap_samples;
    v->text_capable=c->text_capable;
    v->effective_enabled=c->effective_enabled;
    v->monthly_limit=c->monthly_limit;
    v->used=c->used;
    v->remaining=c->monthly_limit>c->used?c->monthly_limit-c->used:0;
    v->scheme_count=c->scheme_count;
    v->schemes[0]=0;
    for (unsigned i=0;i<c->scheme_count;++i) {
        size_t n=strlen(v->schemes);
        if (n && sizeof(v->schemes)-n>4) { memcpy(v->schemes+n,"、",4); n+=3; }
        copy_text(v->schemes+n,sizeof(v->schemes)-n,c->schemes[i].name);
    }
    error_text(c->reason);
}
static void copy_result(AppRecognitionResult *to,const XtAnalysisResult *from)
{
    COPY(to->item_id,from->item_id);
    COPY(to->scheme_id,from->scheme_id);
    COPY(to->scheme_name,from->scheme_name);
    for (unsigned i=0;i<rec.policy.scheme_count;++i)
        if (!strcmp(from->scheme_id,rec.policy.schemes[i].id) && from->scheme_version==rec.policy.schemes[i].version)
            COPY(to->scheme_name,rec.policy.schemes[i].name);
    to->order=from->order;
    to->scheme_version=from->scheme_version;
    COPY(to->output_mode,from->output_mode);
    COPY(to->status,from->status);
    COPY(to->speech_status,from->speech_status);
    to->has_result=from->has_result;
    to->has_alarm=from->has_alarm;
    to->alarm=from->alarm;
    to->speech_ready=from->speech_ready;
    to->label_count=from->label_count;
    memcpy(to->labels,from->labels,sizeof(to->labels));
    COPY(to->summary,from->summary);
    COPY(to->uncertainty,from->uncertainty);
    COPY(to->details,from->details);
    COPY(to->error,from->error);
    COPY(to->speech_error,from->speech_error);
}
static void merge(Slot *slot,const XtAnalysisTask *remote)
{
    AppRecognitionTask *t=&slot->task;
    slot->due=terminal.now+3000;
    if (strcmp(t->request_id,remote->request_id) || remote->status_revision<=t->status_revision ||
        (t->terminal && !remote->terminal) || remote->result_count>APP_RECOGNITION_MAX_RESULTS) return;
    release(slot);
    t->submission=APP_RECOGNITION_ACCEPTED;
    t->status_revision=remote->status_revision;
    t->updated_mono_ms=terminal.now;
    t->terminal=remote->terminal;
    COPY(t->status,remote->status);
    COPY(t->error,remote->error);
    t->result_count=remote->result_count;
    bool speech=false;
    for (unsigned i=0;i<t->result_count;++i) {
        const XtAnalysisResult *r=&remote->results[i];
        copy_result(&t->results[i],r);
        if (!strcmp(r->speech_status,"pending") || !strcmp(r->speech_status,"synthesizing")) speech=true;
    }
    slot->poll=!t->terminal || (speech && terminal.now-(int64_t)t->created_mono_ms<180000);
    if (slot==&rec.slots[rec.latest]) offer(false);
}
static bool authorized(const xt_clip_t *clip)
{
    return terminal.view.live.online && terminal.listen_requested && !terminal.auth.reset &&
        !terminal.session.generation && !terminal.next.kind && rec.active && clip->generation==rec.active &&
        rec.view.config_valid && rec.view.effective_enabled && clip->revision==rec.view.config_revision;
}
static void failure(Slot *slot,const XtAnalysisEvent *e)
{
    AppRecognitionTask *t=&slot->task;
    slot->poll=true;
    slot->due=terminal.now+3000;
    if (e->op==XT_ANALYSIS_STATUS) {
        if (e->status==404 && t->submission==APP_RECOGNITION_SUBMISSION_UNKNOWN) {
            ++slot->missing;
            if (slot->missing>=2 && slot->posts<3 && authorized(&slot->held)) slot->retry=true;
        }
        if (terminal.now-(int64_t)t->created_mono_ms>180000) {
            slot->poll=false;
            t->terminal=1;
            t->submission_abandoned=1;
            COPY(t->error,"任务结果暂时无法确认");
            release(slot);
        }
        return;
    }
    if ((e->status>=400 && e->status<500 && e->status!=408) || e->status==503 || !e->started) {
        slot->poll=false;
        t->terminal=1;
        t->submission=APP_RECOGNITION_REJECTED;
        COPY(t->status,"failed");
        COPY(t->error,e->message[0]?e->message:"识别服务未受理录音");
        release(slot);
        rec.view.effective_enabled=0;
        rec.refresh_at=terminal.now+10000;
        error_text(t->error);
        return;
    }
    t->submission=APP_RECOGNITION_SUBMISSION_UNKNOWN;
    COPY(t->status,"submission_unknown");
    COPY(t->error,"正在按原编号确认上传结果");
    if (!authorized(&slot->held) || slot->posts>=3) { t->submission_abandoned=1; release(slot); }
}
static void complete(void)
{
    XtAnalysisEvent *e=xt_analysis_next();
    if (!e) return;
    bool valid=e->serial==rec.request && e->epoch==terminal.auth.epoch && !rec.forget && !terminal.auth.reset;
    rec.request=0;
    if (valid) {
        rec.view.last_http_status=e->status;
        rec.view.last_code=e->code;
        if (e->op==XT_ANALYSIS_CONFIG) policy(e);
        else if (e->op==XT_ANALYSIS_SPEECH) {
            if (rec.permit_speech && rec.speech_token==rec.token && rec.active==rec.speech_generation) {
                if (!e->error && !xt_listener_speak(rec.active,e->audio,e->length)) {
                    e->audio=NULL;
                    rec.playing=true;
                    rec.play_timeout=terminal.now+1500;
                } else COPY(rec.view.speech_error,"语音获取失败");
            }
        } else {
            Slot *slot=&rec.slots[rec.selected];
            slot->task.http_status=e->status;
            if (e->op==XT_ANALYSIS_SUBMIT) slot->task.upload_bytes=e->uploaded;
            if (!e->error) merge(slot,&e->task);
            else failure(slot,e);
            tasks();
        }
        if (e->status==401 || e->status==403) access_reset(false,"识别授权已失效，正在重新连接");
        changed();
    }
    xt_analysis_release(e);
    if (rec.forget) clear_tasks();
}
static bool send(XtAnalysisJob *q)
{
    q->epoch=terminal.auth.epoch;
    q->serial=serial();
    if (xt_analysis_submit(q)) return false;
    rec.request=q->serial;
    rec.op=q->op;
    return true;
}
static bool upload(unsigned index)
{
    Slot *slot=&rec.slots[index];
    xt_clip_t *c=&slot->held;
    XtAnalysisJob job={.op=XT_ANALYSIS_SUBMIT,.data=c->pcm,.bytes=c->samples*2,.revision=c->revision};
    COPY(job.request,c->request);
    if (!send(&job)) return false;
    ++slot->posts;
    slot->missing=0;
    slot->poll=slot->retry=false;
    slot->task.submission=APP_RECOGNITION_UPLOADING;
    COPY(slot->task.status,"uploading");
    rec.selected=index;
    tasks();
    return true;
}
static void add(xt_clip_t clip)
{
    unsigned index=0;
    uint64_t oldest=UINT64_MAX;
    for (unsigned i=0;i<APP_RECOGNITION_MAX_TASKS;++i) {
        const Slot *s=&rec.slots[i];
        if (s->poll || s->held.ticket || (s->task.request_id[0] && !s->task.terminal)) continue;
        if (s->task.created_mono_ms<oldest) { index=i; oldest=s->task.created_mono_ms; }
    }
    if (oldest==UINT64_MAX) { error_text("识别队列已满"); xt_listener_release(&clip); return; }
    cancel_speech();
    rec.spoken_count=0;
    rec.latest=index;
    Slot *slot=&rec.slots[index];
    memset(slot,0,sizeof(*slot));
    slot->held=clip;
    AppRecognitionTask *t=&slot->task;
    COPY(t->request_id,clip.request);
    COPY(t->event_id,clip.event);
    t->segment_index=clip.index;
    t->config_revision=clip.revision;
    t->sample_start=clip.first;
    t->sample_end=clip.last;
    t->upload_total=clip.samples*2;
    t->created_mono_ms=t->updated_mono_ms=terminal.now;
    rec.view.speech_available=0;
    if (!upload(index)) {
        t->submission=APP_RECOGNITION_REJECTED;
        t->terminal=1;
        COPY(t->error,"上传队列繁忙");
        release(slot);
        tasks();
    }
}
static void schedule(void)
{
    bool online=terminal.view.live.online && !terminal.auth.reset && !terminal.auth.stopping;
    for (unsigned i=0;i<APP_RECOGNITION_MAX_TASKS;++i) {
        Slot *s=&rec.slots[i];
        if (s->held.ticket && !authorized(&s->held) && !(rec.request && rec.selected==i && rec.op==XT_ANALYSIS_SUBMIT)) {
            s->task.submission_abandoned=1;
            release(s);
        }
    }
    if (rec.request || !online) {
        if (!rec.active) {
            xt_clip_t c;
            while (xt_listener_take(&c)) xt_listener_release(&c);
        }
        return;
    }
    if ((rec.visible || terminal.listen_requested) && (rec.refresh || terminal.now>=rec.refresh_at)) {
        if (send(&(XtAnalysisJob){.op=XT_ANALYSIS_CONFIG})) rec.refresh=false;
        return;
    }
    xt_clip_t clip;
    if (xt_listener_take(&clip)) {
        if (authorized(&clip)) add(clip);
        else xt_listener_release(&clip);
        return;
    }
    if (rec.permit_speech && rec.pending && !rec.playing && !rec.view.speech_playing &&
        rec.view.state!=APP_RECOGNITION_CAPTURING && rec.view.state!=APP_RECOGNITION_TAIL &&
        !rec.view.pending_segments) {
        AppRecognitionTask *task=&rec.slots[rec.latest].task;
        for (unsigned i=0;i<task->result_count;++i) if (rec.pending&(1u<<i)) {
            XtAnalysisJob q={.op=XT_ANALYSIS_SPEECH};
            COPY(q.request,task->request_id);
            COPY(q.item,task->results[i].item_id);
            if (send(&q)) {
                rec.speech_token=rec.token;
                rec.speech_generation=rec.active;
                rec.pending&=~(1u<<i);
            }
            return;
        }
    }
    for (unsigned i=0;i<APP_RECOGNITION_MAX_TASKS;++i) {
        Slot *s=&rec.slots[i];
        if (!s->poll) continue;
        if (s->retry && authorized(&s->held)) { (void)upload(i); return; }
        if (terminal.now<s->due) continue;
        XtAnalysisJob q={.op=XT_ANALYSIS_STATUS};
        COPY(q.request,s->task.request_id);
        if (send(&q)) rec.selected=i;
        return;
    }
}
static void samples(const xt_listener_status_t *s)
{
    AppRecognitionSnapshot *v=&rec.view;
    v->aed_ready=s && s->sequence && !s->detector_error;
    v->automatic_supported=v->aed_ready;
    v->enabled=v->requested_enabled && v->runtime_active && v->config_valid && v->effective_enabled;
    if (!v->requested_enabled) v->state=APP_RECOGNITION_OFF;
    else if (!v->enabled || !s) v->state=APP_RECOGNITION_SUSPENDED;
    else {
        v->state=(AppRecognitionState)s->state;
        v->preroll_ms=s->preroll_ms;
        v->tail_remaining_ms=s->tail_remaining_ms;
        v->event_ms=s->event_ms;
        v->pending_segments=s->pending_segments;
        v->segment_index=s->segment_index;
        v->capture_epoch=s->capture_epoch;
        v->sample_end=s->sample_end;
        v->gaps=s->gaps;
        v->dropped_samples=s->dropped_samples;
        v->cooldown_remaining_ms=s->cooldown_remaining_ms;
        v->rms_dbfs=s->rms_dbfs;
        v->aed_db=s->aed_db;
        v->aed_event=s->aed_event;
        v->aed_loud=s->aed_loud;
        v->detector_error=s->detector_error;
        COPY(v->trigger,s->trigger);
        COPY(v->event_id,s->event_id);
        COPY(v->status,s->status);
    }
    if (s && s->speaking) { rec.playing=true; rec.play_timeout=0; }
    else if (terminal.now>=rec.play_timeout) rec.playing=false;
    v->speech_playing=rec.playing;
    if (s && s->speech_error) COPY(v->speech_error,"播报音频不可用");
}
void recognition_tick(uint32_t active,const xt_listener_status_t *s)
{
    AppRecognitionSnapshot *v=&rec.view;
    Terminal *t=&terminal;
    rec.active=active;
    bool permitted=active && t->listen_requested && t->speech_enabled && rec.visible &&
        t->view.live.online && !t->auth.reset && !t->session.generation && !t->next.kind;
    if (rec.permit_speech!=permitted) {
        if (!permitted) cancel_speech();
        else rec.gate_since=t->now;
        rec.permit_speech=permitted;
    }
    complete();
    AppRecognitionState before=v->state;
    v->requested_enabled=t->listen_requested;
    v->cooldown_seconds=t->cooldown;
    v->speech_enabled=t->speech_enabled;
    v->bound=t->view.bound;
    v->binding_epoch=t->auth.epoch;
    v->runtime_active=t->view.live.online && !t->auth.reset;
    samples(s);
    if (rec.request && rec.op==XT_ANALYSIS_SUBMIT && !rec.forget) {
        v->current_task.upload_bytes=xt_analysis_progress();
        if (!authorized(&rec.slots[rec.selected].held)) xt_analysis_cancel();
    }
    if (v->state!=before || t->now>=rec.publish_at) {
        changed();
        rec.publish_at=t->now+200;
    }
    schedule();
}
