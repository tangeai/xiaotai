// SPDX-License-Identifier: MIT
#include "internal.h"
#include "recognition.h"
#include "vision_alarm.h"
#include "xiaotai/vision.h"

typedef struct {
    uint32_t lease,generation;
    bool stopping;
    int64_t retry;
} Sensor;
static struct {
    xiaotai_mutex_t lock;
    atomic_bool ready;
    bool eye_enabled;
    Sensor eye,ear;
    VisionMonitorSnapshot vision,image;
    VisionAlarm alarm;
    char target[96];
    uint64_t owner,trigger;
    AppWakewordSnapshot wake,voice;
    AppRecognitionSnapshot sound;
    xt_listener_config_t settings;
    xt_listener_status_t audio;
    int64_t audio_until;
} watch;

static void alarm_status(void)
{
    terminal.alarm.armed=watch.alarm.armed;
    terminal.alarm.status=watch.alarm.status;
    terminal.alarm.kind=watch.alarm.kind;
    mark();
}
static void disarm(VisionAlarmStatus status)
{
    vision_alarm_disarm(&watch.alarm);
    watch.alarm.status=status;
    watch.target[0]=terminal.alarm.name[0]=0;
    watch.owner=0;
    if (terminal.next.alarm_ticket) session_cancel_pending();
    if (terminal.session.alarm_ticket) session_end(false,NULL);
    alarm_status();
}
static const XtPerson *authorized(void)
{
    if (!watch.alarm.armed || terminal.view.contact_owner_epoch!=watch.owner ||
        !terminal.view.online || !terminal.view.bound || terminal.auth.reset) return NULL;
    const XtPerson *p=find_contact(watch.target,true);
    return p && p->app[0] && p->model[0] ? p:NULL;
}
bool monitor_can_call(uint64_t ticket,const char *peer)
{
    const XtPerson *p=authorized();
    return p && !terminal.count && !terminal.session.generation && !strcmp(p->id,peer) &&
        vision_alarm_can_continue(&watch.alarm,ticket,(uint64_t)terminal.now);
}
void monitor_called(uint64_t ticket,bool success)
{
    if (!ticket) return;
    vision_alarm_finish(&watch.alarm,ticket,success?VISION_ALARM_REQUESTED:VISION_ALARM_FAILED);
    alarm_status();
}
void monitor_refresh_contacts(void)
{
    if (!watch.alarm.armed || terminal.auth.book_serial[1]) return;
    const XtPerson *p=authorized();
    if (!p) { disarm(VISION_ALARM_AUTH_LOST); return; }
    COPY(terminal.alarm.name,p->name);
    mark();
}
static void alarm_tick(void)
{
    if (!watch.alarm.armed) return;
    VisionMonitorSnapshot *v=&watch.vision;
    unsigned candidate=(v->flame_detected?VISION_ALARM_FIRE:0)|(v->fall_suspected?VISION_ALARM_FALL:0);
    unsigned confirmed=(v->flame_confirmed?VISION_ALARM_FIRE:0)|(v->fall_confirmed?VISION_ALARM_FALL:0);
    /* The worker may have sampled after the start of this owner tick.
     * Take the monotonic reference after reading the immutable frame. */
    uint64_t now=(uint64_t)xiaotai_time_us()/1000;
    uint64_t ticket=vision_alarm_observe(&watch.alarm,now,v->sample_ms,candidate,confirmed);
    if (!ticket) {
        if (watch.alarm.status!=terminal.alarm.status) alarm_status();
        return;
    }
    const XtPerson *p=authorized();
    if (!p) vision_alarm_finish(&watch.alarm,ticket,VISION_ALARM_UNAVAILABLE);
    else if (terminal.count || terminal.session.generation || terminal.next.kind)
        vision_alarm_finish(&watch.alarm,ticket,VISION_ALARM_BUSY);
    else if (!vision_alarm_can_dispatch(&watch.alarm,ticket,now,v->sample_ms,confirmed,v->same_source_fire_ms))
        vision_alarm_finish(&watch.alarm,ticket,VISION_ALARM_EXPIRED);
    else {
        watch.alarm.claimed=1;
        session_queue((Start){.kind=APP_UI_WECHAT,.video=true,.person=*p,.alarm_ticket=ticket,.deadline=terminal.now+5000});
    }
    alarm_status();
}
static void pause_sensor(Sensor *s)
{
    if (!s->lease || s->stopping) return;
    s->stopping=true;
    if (s==&watch.ear) {
        xt_listener_silence();
        (void)xt_listener_configure(&(xt_listener_config_t){0});
    } else xt_vision_end(s->generation);
}
static void revoke(uint32_t lease,xiaotai_revoke_t reason,void *ctx)
{
    (void)reason;
    Sensor *s=ctx;
    if (s->lease==lease) pause_sensor(s);
}
static bool acquire(Sensor *s)
{
    if (s==&watch.eye && terminal.session.camera_until) return false;
    if (s->lease || s->retry>terminal.now || terminal.next.kind || terminal.auth.reset ||
        terminal.auth.stopping || terminal.count) return false;
    uint32_t resources=s==&watch.ear?XIAOTAI_RESOURCE_AUDIO_IN|XIAOTAI_RESOURCE_AUDIO_OUT:XIAOTAI_RESOURCE_CAMERA;
    if (xiaotai_activity_resources()&resources) return false;
    xiaotai_activity_t activity={.name=s==&watch.ear?"listen":"vision",.resources=resources,
        .generation=serial(),.revoked=revoke,.ctx=s};
    if (xiaotai_activity_begin(&activity,&s->lease)) return false;
    s->generation=activity.generation;
    return true;
}
static void release_sensor(Sensor *s)
{
    xiaotai_activity_end(s->lease);
    s->generation=s->lease=0;
    s->stopping=false;
}
static void eye_tick(void)
{
    Sensor *s=&watch.eye;
    VisionMonitorSnapshot *v=&watch.vision;
    if (!watch.eye_enabled || terminal.auth.reset || terminal.auth.stopping) pause_sensor(s);
    if (s->stopping && xt_vision_idle()) release_sensor(s);
    if (!watch.eye_enabled) { *v=(VisionMonitorSnapshot){.state=VISION_OFF}; return; }
    if (!terminal.config.vision_monitor) {
        *v=(VisionMonitorSnapshot){.state=VISION_ERROR,.error=-ENOTSUP};
        return;
    }
    if (acquire(s)) {
        int rc=xt_vision_begin(s->generation);
        if (rc) {
            s->retry=terminal.now+5000;
            release_sensor(s);
            *v=(VisionMonitorSnapshot){.state=VISION_ERROR,.error=rc};
            return;
        }
        *v=(VisionMonitorSnapshot){.enabled=1,.state=VISION_STARTING};
    }
    if (s->lease && !s->stopping) {
        (void)xt_vision_read(s->generation,v);
        if (v->state==VISION_ERROR) { s->retry=terminal.now+5000; pause_sensor(s); }
    } else if (s->retry<=terminal.now) *v=(VisionMonitorSnapshot){.enabled=1,.state=VISION_PAUSED};
    alarm_tick();
}
static void wake_tick(const xt_wake_status_t *data)
{
    AppWakewordSnapshot *v=&watch.wake;
    v->sensitivity=(int)terminal.wake_level;
    v->requested=terminal.wake_level!=0;
    v->subscribed=data && v->requested;
    v->ready=data && data->ready;
    if (!v->requested) {
        v->state=APP_WAKEWORD_OFF;
        v->error=terminal.config.wakeword?0:-ENOTSUP;
        return;
    }
    if (!data || data->level!=terminal.wake_level) { v->state=APP_WAKEWORD_WAITING; return; }
    v->threshold=data->threshold;
    v->error=data->error;
    v->state=data->error?APP_WAKEWORD_ERROR:data->cooldown?APP_WAKEWORD_COOLDOWN:
        data->warmed?APP_WAKEWORD_LISTENING:APP_WAKEWORD_WARMUP;
    v->score=data->score;
    if (data->max_score>v->max_score) v->max_score=data->max_score;
    v->pcm_peak=data->peak;
    v->pcm_rms=data->rms;
    v->input_min=data->input_min;
    v->input_max=data->input_max;
    v->inferences=data->inferences;
    v->gaps=data->gaps;
    v->valid_samples=data->valid_samples;
    v->inference_total_us=data->total_us;
    v->inference_max_us=data->max_us;
    v->arena_used=data->used;
    v->arena_capacity=data->capacity;
    v->permission_generation=watch.ear.generation;
    if (data->triggered<=watch.trigger) return;
    watch.trigger=data->triggered;
    if (terminal.view.online && !terminal.session.generation && !terminal.next.kind && !terminal.count &&
        !terminal.auth.reset && !watch.audio.speaking) {
        ++v->triggered;
        session_queue((Start){.kind=APP_UI_AI});
    } else ++v->rejected;
}
static void ear_tick(void)
{
    Sensor *s=&watch.ear;
    const AppRecognitionSnapshot *v=recognition_view();
    bool online=terminal.view.online && terminal.view.bound && !terminal.auth.reset && !terminal.auth.stopping;
    bool capture=online && terminal.listen_requested && v->effective_enabled && v->config_valid;
    bool required=online && (capture || terminal.wake_level);
    if (!required || terminal.session.generation || terminal.next.kind) pause_sensor(s);
    if (s->stopping && xt_listener_idle()) {
        /* The listener is no longer submitting prompts. It is now safe for
         * the stream controller to free the playback and microphone queues. */
        if (xt_stream_phase()!=XT_STREAM_IDLE) xt_stream_end(s->generation);
        if (xt_stream_phase()==XT_STREAM_IDLE) release_sensor(s);
    }
    if (required && !terminal.session.generation && acquire(s)) {
        watch.audio=(xt_listener_status_t){0};
        watch.settings=(xt_listener_config_t){0};
        watch.audio_until=0;
        watch.trigger=0;
        xt_stream_config_t cfg={.generation=s->generation,.volume=terminal.output_muted?0:terminal.view.volume,
            .observe=xt_listener_observe,.buffered=true};
        if (xt_stream_begin(&cfg)) {
            release_sensor(s);
            s->retry=terminal.now+5000;
        }
    }
    const xt_listener_status_t *status=NULL;
    if (s->lease && !s->stopping) {
        if (xt_stream_phase()==XT_STREAM_FAILED) {
            s->retry=terminal.now+5000;
            pause_sensor(s);
        } else {
            xt_listener_config_t cfg={.generation=s->generation,.capture=capture,.cap_samples=v->cap_samples,
                .cooldown=terminal.cooldown,.revision=v->config_revision,.sensitivity=terminal.wake_level};
            const xt_listener_config_t *last=&watch.settings;
            if (last->generation!=cfg.generation || last->capture!=cfg.capture || last->revision!=cfg.revision ||
                last->cap_samples!=cfg.cap_samples || last->sensitivity!=cfg.sensitivity || last->cooldown!=cfg.cooldown) {
                watch.audio_until=0;
                if (cfg.sensitivity!=last->sensitivity) watch.trigger=0;
                if (!xt_listener_configure(&cfg)) watch.settings=cfg;
                else { s->retry=terminal.now+5000; pause_sensor(s); }
            }
            if (!s->stopping && xt_stream_phase()==XT_STREAM_READY) {
                /* A nonblocking read can miss a worker publication. Keep only
                 * the last view for this exact lease and configuration, for
                 * at most 250 ms. Any stop or reconfiguration bypasses it. */
                if (xt_listener_read(s->generation,&watch.audio)) watch.audio_until=terminal.now+250;
                if (watch.audio.generation==s->generation && terminal.now<watch.audio_until)
                    status=&watch.audio;
            } else watch.audio_until=0;
        }
    }
    wake_tick(status?&status->wake:NULL);
    recognition_tick(status?s->generation:0,status);
}
void monitor_tick(void)
{
    eye_tick();
    ear_tick();
    if (xiaotai_mutex_lock(&watch.lock,0)) {
        watch.image=watch.vision;
        watch.voice=watch.wake;
        const AppRecognitionSnapshot *v=recognition_view();
        if (watch.sound.revision!=v->revision) watch.sound=*v;
        xiaotai_mutex_unlock(&watch.lock);
    }
}
void monitor_notice(void) { recognition_refresh(); }
int monitor_init(void)
{
    int rc=xiaotai_mutex_init(&watch.lock);
    if (rc) return rc;
    watch.voice.error=terminal.config.wakeword?0:-ENOTSUP;
    recognition_init();
    atomic_store(&watch.ready,true);
    return 0;
}
void monitor_release(void)
{
    if (!atomic_exchange(&watch.ready,false)) return;
    recognition_wipe();
    xiaotai_mutex_deinit(&watch.lock);
    xiaotai_identity_wipe(&watch,sizeof(watch));
}
bool monitor_busy(void)
{
    return watch.eye.lease || watch.ear.lease || recognition_pending();
}
void monitor_reset(void)
{
    if (watch.alarm.armed) disarm(VISION_ALARM_AUTH_LOST);
    if (terminal.auth.unbind || terminal.auth.stopping) watch.eye_enabled=false;
    pause_sensor(&watch.eye);
    pause_sensor(&watch.ear);
    recognition_reset();
}
void monitor_command(const AppUiRequest *q)
{
    if (q->value && (q->action==APP_UI_ACT_SOUND || q->action==APP_UI_ACT_SPEECH ||
                     q->action==APP_UI_ACT_WAKEWORD)) {
        const Access *a=&terminal.auth;
        bool local=q->action==APP_UI_ACT_WAKEWORD && xiaotai_identity_state()==XIAOTAI_IDENTITY_ABSENT;
        if (a->reset || a->stopping || a->storage || a->temporary || a->reporting ||
            (!local && (!terminal.view.bound || xiaotai_identity_state()!=XIAOTAI_IDENTITY_VALID))) {
            notice(NULL,"请完成绑定后重新确认");
            return;
        }
    }
    switch (q->action) {
    case APP_UI_ACT_VISION:
        watch.eye_enabled=!!q->value;
        watch.eye.retry=0;
        if (!watch.eye_enabled) disarm(VISION_ALARM_OFF);
        break;
    case APP_UI_ACT_VISION_LEAVE:
        if (!watch.alarm.armed) watch.eye_enabled=false;
        break;
    case APP_UI_ACT_ALARM_ARM: {
        const XtPerson *p=find_contact(q->text,true);
        if (!terminal.config.vision_monitor || !p || !p->app[0] || !p->model[0] || !terminal.view.online ||
            q->contact_owner_epoch!=terminal.view.contact_owner_epoch || watch.alarm.armed ||
            terminal.auth.book_serial[1]) { notice(NULL,"请重新确认告警联系人"); return; }
        watch.owner=q->contact_owner_epoch;
        COPY(watch.target,p->id);
        COPY(terminal.alarm.name,p->name);
        watch.eye_enabled=true;
        vision_alarm_arm(&watch.alarm,(uint64_t)terminal.now);
        alarm_status();
        break;
    }
    case APP_UI_ACT_ALARM_DISARM: disarm(VISION_ALARM_OFF); break;
    case APP_UI_ACT_WAKEWORD:
        if ((!terminal.config.wakeword && q->value) || (unsigned)q->value>3) {
            notice(NULL,"离线唤醒模型未安装");
            return;
        }
        terminal.wake_level=(unsigned)q->value;
        preferences_change();
        break;
    default: recognition_command(q); break;
    }
}
static bool lock_snapshot(void)
{
    return atomic_load(&watch.ready) && xiaotai_mutex_lock(&watch.lock,XIAOTAI_WAIT_FOREVER);
}
void vision_monitor_snapshot(VisionMonitorSnapshot *out)
{
    if (!out) return;
    if (!lock_snapshot()) { *out=(VisionMonitorSnapshot){0}; return; }
    *out=watch.image;
    xiaotai_mutex_unlock(&watch.lock);
}
void app_wakeword_snapshot(AppWakewordSnapshot *out)
{
    if (!out) return;
    if (!lock_snapshot()) { *out=(AppWakewordSnapshot){0}; return; }
    *out=watch.voice;
    xiaotai_mutex_unlock(&watch.lock);
}
int app_recognition_snapshot(AppRecognitionSnapshot *out)
{
    if (!out || !lock_snapshot()) return -EAGAIN;
    *out=watch.sound;
    xiaotai_mutex_unlock(&watch.lock);
    return 0;
}
static int post(AppUiAction action,int value)
{
    return app_ui_submit(&(AppUiRequest){.action=action,.value=value});
}
int app_model_set_monitor_enabled(int value)
{
    if (value && !terminal.config.sound_monitor) return -ENOTSUP;
    return post(APP_UI_ACT_SOUND,!!value);
}
int app_recognition_set_cooldown(unsigned s)
{
    if (s!=30 && s!=60 && s!=120) return -EINVAL;
    return post(APP_UI_ACT_COOLDOWN,(int)s);
}
int app_recognition_set_speech_enabled(int value) { return post(APP_UI_ACT_SPEECH,!!value); }
int app_recognition_replay(void) { return post(APP_UI_ACT_REPLAY,1); }
void app_recognition_stop_speech(void) { (void)post(APP_UI_ACT_STOP_SPEECH,0); }
void app_recognition_set_page_visible(int value) { (void)post(APP_UI_ACT_RECOGNITION_PAGE,!!value); }
void app_recognition_refresh(void) { (void)post(APP_UI_ACT_RECOGNITION_REFRESH,1); }
int app_wakeword_set_sensitivity(int level)
{
    if ((unsigned)level>3) return -EINVAL;
    if (level && !terminal.config.wakeword) return -ENOTSUP;
    return post(APP_UI_ACT_WAKEWORD,level);
}
void app_model_vision_enable(int enabled) { (void)post(APP_UI_ACT_VISION,!!enabled); }
void app_model_vision_leave(void) { (void)post(APP_UI_ACT_VISION_LEAVE,0); }
int app_model_vision_alarm_arm(const char *id,uint64_t owner_epoch)
{
    AppUiRequest q={.action=APP_UI_ACT_ALARM_ARM,.contact_owner_epoch=owner_epoch};
    if (!id || !*id || strlen(id)>=sizeof(q.text)) return -EINVAL;
    COPY(q.text,id);
    return app_ui_submit(&q);
}
void app_model_vision_alarm_disarm(void) { (void)post(APP_UI_ACT_ALARM_DISARM,1); }
