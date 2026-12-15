/* SPDX-License-Identifier: MIT
 * Product state/controller. LVGL and TiRTC never call one another. Callbacks
 * copy bounded observations; settings I/O and hardware controls run here.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "app_model.h"
#include "xiaotai_contacts.h"
#include "app_identity.h"
#include "app_control.h"
#include "app_network.h"
#include "device_observer.h"
#include "device_reference.h"
#include "device_vision_alarm_action.h"
#include "rv1106_media.h"
#include "app_recognition.h"
#include "app_recognition_speech.h"
#include "app_wakeword.h"
#include "tirtc_stream.h"
#include "vision_monitor.h"
#ifdef APP_WITH_UI
#include "app_video.h"
#endif
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define CAPTION_QUEUE_CAPACITY 16u
#define CAPTION_MAX_AGE_MS 15000u
#define CAPTION_MIN_VISIBLE_MS 700u
#define VISION_RETRY_MS 10000u
typedef struct {
    char text[512];
    uint64_t generation, queued_ms, queued_ns, serial, segment;
    uint32_t audio_pts;
    int is_final;
} PendingCaption;
typedef struct {
    unsigned business, mask;
    uint64_t generation;
    int muted;
} PendingMute;
#define MUTE_QUEUE_CAPACITY 8u

static uint64_t model_monotonic_ns(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC,&now)) return 0;
    return (uint64_t)now.tv_sec*1000000000u+(uint64_t)now.tv_nsec;
}
static uint64_t model_monotonic_ms(void) { return model_monotonic_ns()/1000000u; }

static struct {
    pthread_mutex_t lock;
    pthread_mutex_t monitor_lock;
    pthread_t thread;
    AppUiSnapshot state;
    atomic_bool stop;
    /* Failure counters are lock-free in SDK callbacks. Session/connection
     * state comes exclusively from the runtime's observed_session snapshot. */
    atomic_uint events[6];
    unsigned seen[6];
    PendingCaption captions[CAPTION_QUEUE_CAPACITY];
    unsigned caption_head, caption_count, caption_dropped;
    uint64_t caption_serial, caption_visible_ms, caption_visible_queued_ns;
    uint64_t caption_visible_generation, caption_visible_segment;
    Rv1106PlaybackClock playback_clock;
    int playback_result;
    PendingMute mute_queue[MUTE_QUEUE_CAPACITY];
    unsigned mute_head, mute_count, mute_rejected;
    uint64_t binding_epoch;
    char binding_device[64];
    int contacts_blocked, wechat_checked;
    uint64_t quick_after;
    atomic_bool binding_invalid, monitor_binding_reset;
    int started, observer_installed, dirfd, settings_dirty, expression_dirty, applied_volume;
    int room_page_visible, room_visibility_dirty, room_entry_pending;
    uint64_t room_visibility_serial;
    unsigned monitor_saved_cooldown;
    int monitor_saved_speech, monitor_saved_enabled;
    char monitor_identity[65]; /* Recorded only on an explicit enable or verified restore. */
    VisionAlarm vision_alarm;
    char vision_contact_id[96], vision_contact_name[96];
    uint64_t vision_owner_epoch, vision_retry_at;
} model = {.lock = PTHREAD_MUTEX_INITIALIZER, .monitor_lock = PTHREAD_MUTEX_INITIALIZER,
    .dirfd = -1, .applied_volume = -1};

static void model_erase(void *memory,size_t size) {
    volatile unsigned char *p=memory;
    while(size--) *p++=0;
}
static void copy(char *dst, size_t cap, const char *src) {
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= cap) { n = cap-1; while (n && ((unsigned char)src[n]&0xc0)==0x80) --n; }
    memcpy(dst, src, n); dst[n] = 0;
}
static const AppUiContact *vision_contact_locked(const char *id) {
    for (int i=0; i<model.state.contact_count; ++i) {
        const AppUiContact *contact=&model.state.contacts[i];
        if (contact->wechat && !strcmp(contact->id,id)) return contact;
    }
    return NULL;
}
static void vision_disarm_locked(VisionAlarmStatus reason) {
    vision_alarm_disarm(&model.vision_alarm);
    model.vision_alarm.status=reason;
    model_erase(model.vision_contact_id,sizeof(model.vision_contact_id));
    model_erase(model.vision_contact_name,sizeof(model.vision_contact_name));
    model.vision_owner_epoch=0;
    model.vision_retry_at=0;
}
void app_model_vision_enable(int enabled) {
    pthread_mutex_lock(&model.lock);
    if (!enabled) vision_disarm_locked(VISION_ALARM_OFF);
    vision_monitor_set_enabled(enabled);
    pthread_mutex_unlock(&model.lock);
}
void app_model_vision_leave(void) {
    pthread_mutex_lock(&model.lock);
    if (!model.vision_alarm.armed) vision_monitor_set_enabled(0);
    pthread_mutex_unlock(&model.lock);
}
int app_model_vision_alarm_arm(const char *id,uint64_t contact_owner_epoch) {
    if (!id || !*id || strnlen(id,sizeof(model.vision_contact_id))==sizeof(model.vision_contact_id))
        return -EINVAL;
    pthread_mutex_lock(&model.lock);
    const AppUiContact *contact=vision_contact_locked(id);
    int result=0;
    if (!model.state.online || !model.state.bound || atomic_load(&model.binding_invalid)) result=-ENETDOWN;
    else if (!contact || model.contacts_blocked || contact_owner_epoch!=model.state.contact_owner_epoch)
        result=-ESTALE;
    else if (model.vision_alarm.armed) result=-EALREADY;
    else {
        copy(model.vision_contact_id,sizeof(model.vision_contact_id),contact->id);
        copy(model.vision_contact_name,sizeof(model.vision_contact_name),contact->name);
        model.vision_owner_epoch=contact_owner_epoch;
        vision_alarm_arm(&model.vision_alarm,model_monotonic_ms());
        vision_monitor_set_enabled(1);
        VisionMonitorSnapshot view;
        vision_monitor_snapshot(&view);
        if (!view.enabled) {
            vision_disarm_locked(VISION_ALARM_OFF);
            result=view.error ? view.error : -EIO;
        }
    }
    pthread_mutex_unlock(&model.lock);
    return result;
}
void app_model_vision_alarm_disarm(void) {
    pthread_mutex_lock(&model.lock);
    vision_disarm_locked(VISION_ALARM_OFF);
    pthread_mutex_unlock(&model.lock);
}
void app_model_vision_alarm_snapshot(AppVisionAlarmSnapshot *out) {
    if (!out) return;
    pthread_mutex_lock(&model.lock);
    *out=(AppVisionAlarmSnapshot){.armed=model.vision_alarm.armed,
        .status=model.vision_alarm.status,.kind=model.vision_alarm.kind};
    copy(out->name,sizeof(out->name),model.vision_contact_name);
    pthread_mutex_unlock(&model.lock);
}
static unsigned vision_confirmed(const VisionMonitorSnapshot *view) {
    return (view->flame_confirmed ? VISION_ALARM_FIRE : 0) |
           (view->fall_confirmed ? VISION_ALARM_FALL : 0);
}
static int vision_ticket_matches_locked(const char *target, const char *ticket) {
    char serial[24];
    snprintf(serial,sizeof(serial),"%llu",(unsigned long long)model.vision_alarm.serial);
    return model.vision_alarm.armed && !strcmp(target,model.vision_contact_id) && !strcmp(ticket,serial);
}
static int vision_contact_allowed_locked(void) {
    return model.state.online && model.state.bound && !model.contacts_blocked &&
        !atomic_load(&model.stop) && !atomic_load(&model.binding_invalid) &&
        model.vision_owner_epoch==model.state.contact_owner_epoch && vision_contact_locked(model.vision_contact_id);
}
static uint64_t vision_matching_ticket_locked(const DeviceProductAction *action) {
    return action && action->type==DEVICE_ACTION_VISION_ALARM &&
        model.vision_alarm.status==VISION_ALARM_PENDING && vision_ticket_matches_locked(action->target,action->reason)
        ? model.vision_alarm.serial : 0;
}
int device_product_vision_alarm_ring_allowed(const char *target,const char *ticket) {
    pthread_mutex_lock(&model.lock);
    int allowed=vision_ticket_matches_locked(target,ticket) && vision_contact_allowed_locked() &&
        ((model.vision_alarm.status==VISION_ALARM_PENDING && model.vision_alarm.claimed) ||
          model.vision_alarm.status==VISION_ALARM_REQUESTED);
    pthread_mutex_unlock(&model.lock);
    return allowed;
}
int device_product_vision_alarm_check(const DeviceProductAction *action,int phase) {
    if (phase!=DEVICE_VISION_ALARM_CLAIM && phase!=DEVICE_VISION_ALARM_CONTINUE) return 0;
    pthread_mutex_lock(&model.lock);
    uint64_t ticket=vision_matching_ticket_locked(action);
    int allowed=ticket && vision_contact_allowed_locked();
    if (allowed && phase==DEVICE_VISION_ALARM_CLAIM) {
        VisionMonitorSnapshot view;
        vision_monitor_snapshot(&view);
        allowed=vision_alarm_can_dispatch(&model.vision_alarm,ticket,model_monotonic_ms(),
                                          view.sample_ms,vision_confirmed(&view),
                                          view.same_source_fire_ms);
        if (allowed) model.vision_alarm.claimed=1;
    } else if (allowed) allowed=vision_alarm_can_continue(&model.vision_alarm,ticket,model_monotonic_ms());
    pthread_mutex_unlock(&model.lock);
    return allowed;
}
void device_product_vision_alarm_result(const DeviceProductAction *action,int result) {
    pthread_mutex_lock(&model.lock);
    uint64_t ticket=vision_matching_ticket_locked(action);
    if (ticket && result==-EACCES) {
        vision_disarm_locked(VISION_ALARM_AUTH_LOST);
        vision_monitor_set_enabled(0);
    } else if (ticket) {
        VisionAlarmStatus status=!result ? VISION_ALARM_REQUESTED :
            result==-EBUSY ? VISION_ALARM_BUSY :
            result==-ESTALE ? VISION_ALARM_EXPIRED : VISION_ALARM_FAILED;
        vision_alarm_finish(&model.vision_alarm,ticket,status);
    }
    pthread_mutex_unlock(&model.lock);
}
static void vision_alarm_tick(int stream_busy) {
    pthread_mutex_lock(&model.lock);
    if (!model.vision_alarm.armed) goto done;
    VisionMonitorSnapshot view;
    vision_monitor_snapshot(&view);
    uint64_t now=model_monotonic_ms();
    if (view.state!=VISION_ERROR) model.vision_retry_at=0;
    else if (!model.vision_retry_at) model.vision_retry_at=now+VISION_RETRY_MS;
    else if (now>=model.vision_retry_at) {
        model.vision_retry_at=0;
        vision_monitor_set_enabled(0);
        vision_monitor_set_enabled(1);
    }
    unsigned candidates=(view.flame_detected ? VISION_ALARM_FIRE : 0) |
                        (view.fall_suspected ? VISION_ALARM_FALL : 0);
    uint64_t ticket=vision_alarm_observe(&model.vision_alarm,now,
                                        view.sample_ms,candidates,vision_confirmed(&view));
    if (!ticket) goto done;
    VisionAlarmStatus status=VISION_ALARM_PENDING;
    if (!model.state.online || !model.state.bound || atomic_load(&model.binding_invalid))
        status=VISION_ALARM_UNAVAILABLE;
    else if (stream_busy || model.state.session!=APP_UI_IDLE || model.state.incoming ||
             model.state.connected) status=VISION_ALARM_BUSY;
    else {
        DeviceProductAction action={.type=DEVICE_ACTION_VISION_ALARM};
        copy(action.target,sizeof(action.target),model.vision_contact_id);
        snprintf(action.reason,sizeof(action.reason),"%llu",(unsigned long long)ticket);
        if (app_control_submit(&action)) status=VISION_ALARM_UNAVAILABLE;
        model_erase(&action,sizeof(action));
    }
    if (status!=VISION_ALARM_PENDING) vision_alarm_finish(&model.vision_alarm,ticket,status);
done:
    pthread_mutex_unlock(&model.lock);
}
static void caption_set_locked(AppUiAiSpeaker speaker,const char *text) {
    char value[sizeof(model.state.ai_text)];
    copy(value,sizeof(value),speaker==APP_UI_SPEAKER_NONE?"":text);
    if (!value[0]) speaker=APP_UI_SPEAKER_NONE;
    if (model.state.ai_speaker!=speaker || strcmp(model.state.ai_text,value)) {
        copy(model.state.ai_text,sizeof(model.state.ai_text),value);
        model.state.ai_speaker=speaker;
        ++model.state.revision;
    }
    model_erase(value,sizeof(value));
}
static void caption_pop_locked(void) {
    if (!model.caption_count) return;
    model_erase(&model.captions[model.caption_head],sizeof(model.captions[0]));
    model.caption_head=(model.caption_head+1u)%CAPTION_QUEUE_CAPACITY;
    --model.caption_count;
}
static void caption_clear_pending_locked(void) {
    model_erase(model.captions,sizeof(model.captions));
    model.caption_head=model.caption_count=0;
    model.caption_visible_ms=model.caption_visible_queued_ns=0;
    model.caption_visible_generation=model.caption_visible_segment=0;
}
static void caption_reset_locked(void) {
    caption_clear_pending_locked();
    caption_set_locked(APP_UI_SPEAKER_NONE,"");
}
static AppUiSession session(DeviceBusiness business) {
    switch (business) {
    case DEVICE_BUSINESS_STREAM: return APP_UI_STREAM;
    case DEVICE_BUSINESS_VOIP: return APP_UI_WECHAT;
    case DEVICE_BUSINESS_AI: return APP_UI_AI;
    case DEVICE_BUSINESS_CALL: return APP_UI_CALL;
    case DEVICE_BUSINESS_ROOM: return APP_UI_ROOM;
    default: return APP_UI_IDLE;
    }
}
static void product_event(const DeviceProductEvent *event) {
    if (!event || event->business < 1 || event->business > 5 ||
        event->type != DEVICE_SESSION_FAILED) return;
    atomic_fetch_add(&model.events[event->business], 1u);
}
static void apply_events_locked(void) {
    for (int i=1; i<=5; ++i) {
        unsigned value = atomic_load(&model.events[i]);
        if (value == model.seen[i]) continue;
        model.seen[i] = value;
        AppUiSession s = session((DeviceBusiness)i);
        if (model.state.session == s || model.state.session == APP_UI_IDLE)
            copy(model.state.error, sizeof(model.state.error), "连接失败，请稍后重试");
        ++model.state.revision;
    }
}
void app_ui_snapshot(AppUiSnapshot *out) {
    if (!out) return;
    pthread_mutex_lock(&model.lock); apply_events_locked(); *out = model.state; pthread_mutex_unlock(&model.lock);
}
void app_model_phase(AppUiPhase phase, const char *status, const char *error) {
    app_control_set_ready(phase == APP_UI_ONLINE);
    pthread_mutex_lock(&model.lock);
    model.state.phase = phase; model.state.online = phase == APP_UI_ONLINE;
    if (!model.state.online) caption_reset_locked();
    if (model.state.online) { model.state.bound = 1; model.state.binding_code[0] = 0; }
    copy(model.state.status, sizeof(model.state.status), status);
    copy(model.state.error, sizeof(model.state.error), error);
    ++model.state.revision; pthread_mutex_unlock(&model.lock);
}
static void observed_phase(DeviceObservedPhase phase, const char *status, const char *error) {
    (void)status;
    const char *text="设备状态待检查", *failure="设备连接异常，请稍后重试";
    switch(phase) {
    case DEVICE_OBS_STARTING: text="设备启动中"; break;
    case DEVICE_OBS_OFFLINE: text="网络未连接"; failure="网络连接已断开"; break;
    case DEVICE_OBS_TIME_SYNC: text="正在同步设备时间"; failure="设备时间尚未同步，请稍后重试"; break;
    case DEVICE_OBS_CONNECTING: text="正在连接设备服务"; failure="无法连接服务，请稍后重试"; break;
    case DEVICE_OBS_BINDING: text="等待绑定设备"; failure="设备绑定暂不可用，请稍后重试"; break;
    case DEVICE_OBS_ONLINE: text="设备在线"; break;
    case DEVICE_OBS_ERROR: break;
    default: phase=DEVICE_OBS_ERROR; break;
    }
    app_model_phase((AppUiPhase)phase,text,error && error[0]?failure:NULL);
}
static void revoke_contacts_locked(void) {
    if (model.vision_alarm.armed) {
        vision_disarm_locked(VISION_ALARM_AUTH_LOST);
        vision_monitor_set_enabled(0);
    }
    if(model.contacts_blocked)return;
    model.contacts_blocked=1;
    model.wechat_checked=0;
    ++model.state.contact_owner_epoch;
    memset(model.state.contacts,0,sizeof(model.state.contacts));
    model.state.contact_count=model.state.contacts_loading=0;
}
static void observed_binding(const char *code, int64_t expires) {
    if (code && code[0]) atomic_store(&model.monitor_binding_reset,1);
    pthread_mutex_lock(&model.lock);
    copy(model.state.binding_code, sizeof(model.state.binding_code), code);
    model.state.binding_expires = expires;
    if (code && code[0]) { revoke_contacts_locked(); model.state.bound = model.state.online = 0; model.state.phase = APP_UI_BINDING; }
    ++model.state.revision; pthread_mutex_unlock(&model.lock);
}
static void observed_contacts(int wechat, const DeviceObservedContact *items, size_t count) {
    if (!items && count) return;
    wechat = !!wechat;
    pthread_mutex_lock(&model.lock);
    if(model.contacts_blocked){pthread_mutex_unlock(&model.lock);return;}
    int n = 0;
    for (int i=0; i<model.state.contact_count; ++i)
        if (model.state.contacts[i].wechat != wechat) model.state.contacts[n++] = model.state.contacts[i];
    for (size_t i=0; i<count && n<APP_UI_CONTACTS_MAX; ++i) {
        AppUiContact *out = &model.state.contacts[n++];
        out->index=items[i].index; out->wechat=wechat; out->online=items[i].online;
        copy(out->id,sizeof(out->id),items[i].id); copy(out->name,sizeof(out->name),items[i].name);
    }
    memset(model.state.contacts+n,0,(APP_UI_CONTACTS_MAX-(size_t)n)*sizeof(model.state.contacts[0]));
    model.state.contact_count=n; model.state.contacts_loading=0;
    if (wechat) model.wechat_checked=1;
    if (wechat && model.vision_alarm.armed) {
        const AppUiContact *contact=vision_contact_locked(model.vision_contact_id);
        if (contact) copy(model.vision_contact_name,sizeof(model.vision_contact_name),contact->name);
        else {
            vision_disarm_locked(VISION_ALARM_AUTH_LOST);
            vision_monitor_set_enabled(0);
        }
    }
    ++model.state.revision; pthread_mutex_unlock(&model.lock);
}
static void observed_ai_caption(DeviceObservedAiSpeaker speaker,const char *text,
        const DeviceObservedAiCaption *caption) {
    if (!caption) return;
    uint64_t generation=caption->media_generation;
    uint32_t audio_pts=caption->audio_pts;
    int has_audio_pts=caption->has_audio_pts;
    if (speaker != DEVICE_OBS_AI_NONE && speaker != DEVICE_OBS_AI_USER &&
        speaker != DEVICE_OBS_AI_ASSISTANT) return;
    pthread_mutex_lock(&model.lock);
    /* Only typed captions from the current AI session enter the UI. Legacy
     * connection/listening notices are not dialogue and are not subscribed. */
    if (!atomic_load(&model.stop) && model.state.online && model.state.session == APP_UI_AI) {
        AppUiAiSpeaker next = speaker == DEVICE_OBS_AI_USER ? APP_UI_SPEAKER_USER :
            speaker == DEVICE_OBS_AI_ASSISTANT ? APP_UI_SPEAKER_ASSISTANT : APP_UI_SPEAKER_NONE;
        if (next!=APP_UI_SPEAKER_ASSISTANT || !has_audio_pts) {
            /* ASR is independent of downlink playback and invalidates any old
             * assistant response. Untimed callbacks retain legacy semantics. */
            caption_clear_pending_locked();
            caption_set_locked(next,text);
        } else if (generation && text && text[0]) {
            unsigned tail=(model.caption_head+model.caption_count)%CAPTION_QUEUE_CAPACITY;
            PendingCaption *last=model.caption_count?
                &model.captions[(tail+CAPTION_QUEUE_CAPACITY-1u)%CAPTION_QUEUE_CAPACITY]:NULL;
            char value[sizeof(model.state.ai_text)]; copy(value,sizeof(value),text);
            /* The core supplies paragraph identity; text prefixes or equal
             * PTS cannot distinguish a partial update from a new sentence. */
            PendingCaption *update=NULL;
            for (unsigned i=0;caption->segment && i<model.caption_count;++i) {
                PendingCaption *item=&model.captions[(model.caption_head+i)%CAPTION_QUEUE_CAPACITY];
                if(item->generation==generation && item->segment==caption->segment) { update=item; break; }
            }
            int duplicate=last && last->generation==generation && last->audio_pts==audio_pts &&
                last->segment==caption->segment && !strcmp(last->text,value);
            if (update) {
                copy(update->text,sizeof(update->text),value);
                update->audio_pts=audio_pts; update->is_final=caption->is_final;
                update->serial=++model.caption_serial;
            } else if (!duplicate) {
                /* Saturation keeps recent dialogue, never allocates or blocks
                 * an SDK callback. Dropped plaintext is erased immediately. */
                if (model.caption_count==CAPTION_QUEUE_CAPACITY) {
                    caption_pop_locked(); ++model.caption_dropped;
                    tail=(model.caption_head+model.caption_count)%CAPTION_QUEUE_CAPACITY;
                }
                PendingCaption *pending=&model.captions[tail];
                copy(pending->text,sizeof(pending->text),value);
                pending->generation=generation; pending->audio_pts=audio_pts;
                pending->queued_ns=model_monotonic_ns(); pending->queued_ms=pending->queued_ns/1000000u;
                pending->serial=++model.caption_serial;
                pending->segment=caption->segment; pending->is_final=caption->is_final;
                ++model.caption_count;
            }
            model_erase(value,sizeof(value));
        }
    }
    pthread_mutex_unlock(&model.lock);
}
static void observed_ai_transcript_timed(DeviceObservedAiSpeaker speaker,const char *text,
        uint64_t generation,uint32_t audio_pts,int has_audio_pts) {
    DeviceObservedAiCaption caption={.media_generation=generation,.audio_pts=audio_pts,
        .has_audio_pts=has_audio_pts,.is_final=1};
    observed_ai_caption(speaker,text,&caption);
}
static void observed_ai_transcript(DeviceObservedAiSpeaker speaker,const char *text) {
    observed_ai_transcript_timed(speaker,text,0,0,0);
}
static void caption_playback_tick(void) {
    /* Media uses its own locks. Never query it while holding model.lock: the
     * SDK observer may be called while a session coordinator lock is held. */
    pthread_mutex_lock(&model.lock);
    uint64_t serial=model.caption_serial;
    pthread_mutex_unlock(&model.lock);
    Rv1106PlaybackClock clock={0};
    int result=rv1106_media_playback_clock(&clock);
    uint64_t now=model_monotonic_ms();
    pthread_mutex_lock(&model.lock);
    model.playback_result=result;
    if (!result) model.playback_clock=clock;
    if (atomic_load(&model.stop) || !model.state.online || model.state.session!=APP_UI_AI) {
        caption_reset_locked();
        pthread_mutex_unlock(&model.lock); return;
    }
    /* A flushed assistant paragraph must not survive a manual interrupt with
     * no ASR. A fresh ASR remains visible; only older TTS is affected. */
    if (!result && model.state.ai_speaker==APP_UI_SPEAKER_ASSISTANT &&
        model.caption_visible_generation &&
        (clock.business!=DEVICE_BUSINESS_AI || clock.generation!=model.caption_visible_generation ||
         (clock.reset_mono_ns && model.caption_visible_queued_ns<=clock.reset_mono_ns))) {
        caption_set_locked(APP_UI_SPEAKER_NONE,"");
        model.caption_visible_ms=model.caption_visible_queued_ns=0;
        model.caption_visible_generation=model.caption_visible_segment=0;
    }
    while (model.caption_count) {
        PendingCaption *pending=&model.captions[model.caption_head];
        /* Do not evaluate a new callback against an older clock snapshot. */
        if (pending->serial>serial) break;
        int expired=now>=pending->queued_ms && now-pending->queued_ms>=CAPTION_MAX_AGE_MS;
        int stale=!result && (clock.business!=DEVICE_BUSINESS_AI ||
            clock.generation!=pending->generation ||
            (clock.reset_mono_ns && pending->queued_ns<=clock.reset_mono_ns));
        if (expired || stale) { caption_pop_locked(); ++model.caption_dropped; continue; }
        if (result || !clock.valid || clock.consumed_end_ms<pending->audio_pts) break;
        int update=pending->segment && pending->segment==model.caption_visible_segment &&
            pending->generation==model.caption_visible_generation;
        if (!update && model.caption_visible_ms && now>=model.caption_visible_ms &&
            now-model.caption_visible_ms<CAPTION_MIN_VISIBLE_MS) break;
        caption_set_locked(APP_UI_SPEAKER_ASSISTANT,pending->text);
        if (!update) model.caption_visible_ms=now;
        model.caption_visible_queued_ns=pending->queued_ns;
        model.caption_visible_generation=pending->generation;
        model.caption_visible_segment=pending->segment;
        caption_pop_locked();
        /* At most one paragraph per worker tick, including identical PTS. */
        break;
    }
    pthread_mutex_unlock(&model.lock);
}
static void observed_room(const char *id, int members, int talking) {
    pthread_mutex_lock(&model.lock);
    if(model.state.room.known){pthread_mutex_unlock(&model.lock);return;}
    copy(model.state.room_id,sizeof(model.state.room_id),id);
    model.state.room_members=members > 0 ? members : 0; model.state.talking=!!talking;
    ++model.state.revision; pthread_mutex_unlock(&model.lock);
}
static AppUiRoomPhase room_phase(DeviceObservedRoomPhase phase) {
    switch(phase) {
    case DEVICE_OBS_ROOM_ASSIGNED:return APP_UI_ROOM_ASSIGNED;
    case DEVICE_OBS_ROOM_CONNECTING:return APP_UI_ROOM_CONNECTING;
    case DEVICE_OBS_ROOM_CONNECTED:return APP_UI_ROOM_CONNECTED;
    case DEVICE_OBS_ROOM_PAUSED:return APP_UI_ROOM_PAUSED;
    case DEVICE_OBS_ROOM_RECOVERING:return APP_UI_ROOM_RECOVERING;
    case DEVICE_OBS_ROOM_PENDING:return APP_UI_ROOM_PENDING;
    case DEVICE_OBS_ROOM_ERROR:return APP_UI_ROOM_ERROR;
    default:return APP_UI_ROOM_IDLE;
    }
}
static void observed_room_snapshot(const DeviceObservedRoomSnapshot *value) {
    if(!value)return;
    pthread_mutex_lock(&model.lock);
    AppUiRoomSnapshot *out=&model.state.room;
    memset(out,0,sizeof(*out));out->known=1;
    out->revision=value->revision;out->action_generation=value->action_generation;
    out->phase=room_phase(value->phase);out->assigned=!!value->assigned;
    out->foreground=!!value->foreground;out->connected=!!value->connected;
    out->talking=!!value->talking;out->pending=!!value->pending;
    out->error_code=value->error_code;out->total_members=value->total_members;
    out->members_truncated=!!value->members_truncated;
    copy(out->code,sizeof(out->code),value->room_code);
    copy(out->status,sizeof(out->status),value->status);
    copy(out->error,sizeof(out->error),value->error);
    size_t count=value->member_count;
    if(count>APP_UI_ROOM_MEMBERS_MAX){count=APP_UI_ROOM_MEMBERS_MAX;out->members_truncated=1;}
    out->member_count=(int)count;
    for(size_t n=0;n<count;++n) {
        const DeviceObservedRoomMember *in=&value->members[n];
        AppUiRoomMember *member=&out->members[n];
        copy(member->id,sizeof(member->id),in->device_id[0]?in->device_id:in->participant_id);
        copy(member->name,sizeof(member->name),in->name[0]?in->name:member->id);
        member->online=in->online;member->speaking=!!in->speaking;member->is_self=!!in->is_self;
    }
    copy(model.state.room_id,sizeof(model.state.room_id),out->assigned?out->code:"");
    model.state.room_members=out->total_members>0?out->total_members:0;
    if(model.state.session==APP_UI_ROOM)model.state.talking=out->talking;
    ++model.state.revision;
    pthread_mutex_unlock(&model.lock);
}
void app_model_set_room_page_visible(int visible) {
    visible=!!visible;
    pthread_mutex_lock(&model.lock);
    if(model.room_page_visible!=visible) {
        model.room_page_visible=visible;model.room_visibility_dirty=1;model.room_entry_pending=visible;
        ++model.room_visibility_serial;
    }
    pthread_mutex_unlock(&model.lock);
}
int device_product_room_foreground(void) {
    pthread_mutex_lock(&model.lock);
    int visible=model.room_page_visible && !atomic_load(&model.stop);
    pthread_mutex_unlock(&model.lock);
    return visible;
}
static void room_visibility_tick(void) {
    pthread_mutex_lock(&model.lock);
    int visible=model.room_page_visible,entered=model.room_entry_pending;
    int dirty=model.room_visibility_dirty &&
        (model.state.online || (!visible && model.state.room.known)) && !atomic_load(&model.stop);
    uint64_t serial=model.room_visibility_serial;
    pthread_mutex_unlock(&model.lock);
    if(!dirty)return;
    DeviceProductAction action={.type=DEVICE_ACTION_RAW_COMMAND};
    copy(action.raw_command,sizeof(action.raw_command),visible?(entered?"room view on":"room view restore"):"room view off");
    if(!app_control_submit(&action)) {
        pthread_mutex_lock(&model.lock);
        if(model.room_visibility_serial==serial) {
            model.room_visibility_dirty=0;
            model.room_entry_pending=0;
        }
        pthread_mutex_unlock(&model.lock);
    }
}
static void observed_session(int business, int incoming, int connected, const char *peer) {
    if (!peer) peer = "";
    incoming = !!incoming; connected = !!connected;
    pthread_mutex_lock(&model.lock);
    AppUiSession next=session((DeviceBusiness)business);
    if (next==APP_UI_IDLE) { incoming=connected=0; peer=""; }
    if(model.state.session!=next || model.state.incoming!=incoming ||
       model.state.connected!=connected || strcmp(model.state.peer,peer)) {
        if(model.state.session!=next) {
            if(model.state.session==APP_UI_AI && !strcmp(model.state.error,"视频识别暂不可用"))model.state.error[0]=0;
            model.state.ai_vision_enabled=0;
            model.state.talking=0;
            caption_reset_locked();
            if(next==APP_UI_AI) ++model.state.ai_session_epoch;
            if(next!=APP_UI_IDLE) model.state.error[0]=0;
            if(model.state.session==APP_UI_ROOM && !model.state.room.known) { model.state.room_id[0]=0; model.state.room_members=0; }
        }
        model.state.session=next;model.state.incoming=incoming;model.state.connected=connected;
        if(next!=APP_UI_AI || !connected)model.state.ai_vision_enabled=0;
        copy(model.state.peer,sizeof(model.state.peer),peer);++model.state.revision;
    }
    pthread_mutex_unlock(&model.lock);
    app_recognition_speech_business(next!=APP_UI_IDLE && next!=APP_UI_STREAM);
}
static void observed_action_scope(const DeviceActionScope *scope) {
    DeviceActionScope next={0};
    if(device_action_scope_valid(scope))next=*scope;
    pthread_mutex_lock(&model.lock);
    if(memcmp(&model.state.action_scope,&next,sizeof(next))) {
        model.state.ai_vision_enabled=0;
        model.state.action_scope=next;++model.state.revision;
    }
    pthread_mutex_unlock(&model.lock);
}
static void observed_ai_vision(uint64_t generation,int enabled,const char *error) {
    pthread_mutex_lock(&model.lock);
    if(model.state.session==APP_UI_AI && model.state.connected && generation &&
       model.state.action_scope.kind==DEVICE_BUSINESS_AI &&
       model.state.action_scope.media_generation==generation) {
        int clear_error=(!error || !*error) && !strcmp(model.state.error,"视频识别暂不可用");
        if(model.state.ai_vision_enabled!=!!enabled || (error && *error) || clear_error) {
            model.state.ai_vision_enabled=!!enabled;
            if(error && *error)copy(model.state.error,sizeof(model.state.error),"视频识别暂不可用");
            else if(clear_error)model.state.error[0]=0;
            ++model.state.revision;
        }
    }
    pthread_mutex_unlock(&model.lock);
}
void app_model_runtime_reset(void) {
    app_control_clear_actions();
    pthread_mutex_lock(&model.lock);
    for (int i=1;i<=5;++i) model.seen[i]=atomic_load(&model.events[i]);
    model.state.online=model.state.incoming=model.state.connected=model.state.talking=0;
    model.state.session=APP_UI_IDLE; model.state.room_id[0]=0; model.state.room_members=0;
    memset(&model.state.room,0,sizeof(model.state.room));model.state.room.total_members=-1;
    model.room_visibility_dirty=1;++model.room_visibility_serial;
    model.state.ai_vision_enabled=0;
    model.state.peer[0]=0; memset(&model.state.action_scope,0,sizeof(model.state.action_scope)); caption_reset_locked();
    model.wechat_checked=0;
    model.state.contacts_loading=0; ++model.state.revision;
    pthread_mutex_unlock(&model.lock);
    app_recognition_speech_business(0);
}
static int digits(const char *s, size_t len) {
    if (strlen(s)!=len) return 0;
    for (size_t i=0;i<len;++i) if(s[i]<'0'||s[i]>'9') return 0;
    return 1;
}
static int expression_key_valid(const char *key) {
    size_t n=strnlen(key,32);
    if(!n || n>=32) return 0;
    for(size_t i=0;i<n;++i)
        if(!((key[i]>='a'&&key[i]<='z') || (key[i]>='0'&&key[i]<='9') || key[i]=='_' || key[i]=='-')) return 0;
    return 1;
}
static unsigned call_business(AppUiSession session) {
    return session==APP_UI_WECHAT?DEVICE_BUSINESS_VOIP:
           session==APP_UI_CALL?DEVICE_BUSINESS_CALL:DEVICE_BUSINESS_NONE;
}
/* Private local controls bypass the SDK command ABI. They carry an exact
 * session token and run on the model worker, never the LVGL thread. */
static int queue_mute(const AppUiRequest *r) {
    if(r->value!=0 && r->value!=1) return -EINVAL;
    pthread_mutex_lock(&model.lock);
    unsigned business=call_business(model.state.session);
    int result=0;
    if(!business || !r->media_generation ||
       r->media_generation!=model.state.media_generation) result=-ESTALE;
    else if(model.mute_count==MUTE_QUEUE_CAPACITY) result=-EAGAIN;
    else {
        PendingMute *item=&model.mute_queue[(model.mute_head+model.mute_count)%MUTE_QUEUE_CAPACITY];
        *item=(PendingMute){.business=business,.generation=r->media_generation,.muted=r->value,
            .mask=r->action==APP_UI_ACT_MICROPHONE_MUTE?RV1106_MUTE_MICROPHONE:RV1106_MUTE_CAMERA};
        ++model.mute_count;
    }
    pthread_mutex_unlock(&model.lock);return result;
}
/* The two observed channels preserve platform order within each channel.
 * Walk bounded product snapshots so 24 device entries cannot hide WeChat. */
static int first_wechat_locked(DeviceProductAction *action) {
    const AppUiSnapshot *s=&model.state;
    for (size_t pos=0; pos<(size_t)s->contact_count;) {
        xiaotai_contacts_t batch={0};
        while (pos<(size_t)s->contact_count && batch.count<XIAOTAI_CONTACTS_MAX) {
            const AppUiContact *item=&s->contacts[pos++];
            xiaotai_contact_t *out=&batch.entries[batch.count++];
            out->type=item->wechat?XIAOTAI_CONTACT_VOIP:XIAOTAI_CONTACT_DEVICE;
            size_t n=strlen(item->id);
            if (n<sizeof(out->id)) memcpy(out->id,item->id,n+1);
        }
        xiaotai_contact_t first;
        if (xiaotai_contacts_first_of_type(&batch,XIAOTAI_CONTACT_VOIP,&first)==XIAOTAI_CONTACT_MATCH_OK) {
            if (!first.id[0]) return -EINVAL; /* Never truncate or fall back to an index. */
            action->type=DEVICE_ACTION_DIAL_WX_INDEX;
            strcpy(action->target,first.id);
            /* The runtime rechecks the ID and chooses video when configured. */
            return 0;
        }
    }
    return -ENOENT;
}

int app_model_quick_wechat(uint64_t owner_epoch) {
    DeviceProductAction action={0};
    pthread_mutex_lock(&model.lock);
    uint64_t now=model_monotonic_ms();
    int result;
    if (!model.state.online || !model.state.bound) result=-ENETDOWN;
    else if (model.contacts_blocked || owner_epoch!=model.state.contact_owner_epoch) result=-ESTALE;
    else if (model.state.session!=APP_UI_IDLE || now<model.quick_after) result=-EBUSY;
    else if (!model.wechat_checked) {
        /* A failed initial fetch is not evidence of an empty address book. */
        action.type=DEVICE_ACTION_RAW_COMMAND;
        strcpy(action.raw_command,"wxcontacts");
        result=app_control_submit(&action);
        if (!result) result=-ENODATA;
    } else {
        result=first_wechat_locked(&action);
        if (!result) result=app_control_submit(&action);
    }
    if (!result || result==-ENODATA) model.quick_after=now+1500;
    pthread_mutex_unlock(&model.lock);
    return result;
}

int app_ui_submit(const AppUiRequest *r) {
    if (!r || !memchr(r->text,0,sizeof(r->text)) || !memchr(r->secret,0,sizeof(r->secret)) ||
        !memchr(r->expected_room_code,0,sizeof(r->expected_room_code))) return -EINVAL;
    if (r->action==APP_UI_ACT_VOLUME || r->action==APP_UI_ACT_BRIGHTNESS) {
        if (r->value<0 || r->value>100 || (r->action==APP_UI_ACT_BRIGHTNESS && r->value<5)) return -EINVAL;
        pthread_mutex_lock(&model.lock);
        if(r->action==APP_UI_ACT_VOLUME) model.state.volume=r->value; else model.state.brightness=r->value;
        model.settings_dirty=1; ++model.state.revision; pthread_mutex_unlock(&model.lock); return 0;
    }
    if(r->action==APP_UI_ACT_EXPRESSION_SELECT) {
        if(!expression_key_valid(r->text) || r->value<0 || r->value>1) return -EINVAL;
        pthread_mutex_lock(&model.lock);
        copy(model.state.expression_key,sizeof(model.state.expression_key),r->text);
        model.state.expression_variant=r->value; model.expression_dirty=1;
        ++model.state.revision; pthread_mutex_unlock(&model.lock); return 0;
    }
    if(r->action==APP_UI_ACT_RECONNECT) { device_reference_request_reconnect(); return 0; }
    if(r->action==APP_UI_ACT_MICROPHONE_MUTE || r->action==APP_UI_ACT_CAMERA_MUTE)
        return queue_mute(r);
    AppUiSnapshot snapshot; app_ui_snapshot(&snapshot);
    if((r->action==APP_UI_ACT_ROOM_CREATE || r->action==APP_UI_ACT_ROOM_JOIN ||
        r->action==APP_UI_ACT_ROOM_LEAVE || r->action==APP_UI_ACT_ROOM_SWITCH) && snapshot.room.known) {
        if(!snapshot.online)return -ENETDOWN;
        if(snapshot.room.pending)return -EBUSY;
        const char *expected=snapshot.room.assigned?snapshot.room.code:"";
        if(!r->room_generation || r->room_generation!=snapshot.room.action_generation ||
           strcmp(r->expected_room_code,expected))return -ESTALE;
        if(r->secret[0] && !digits(r->secret,4))return -EINVAL;
        if((r->action==APP_UI_ACT_ROOM_JOIN || r->action==APP_UI_ACT_ROOM_SWITCH) && !digits(r->text,6))return -EINVAL;
        if((r->action==APP_UI_ACT_ROOM_CREATE || r->action==APP_UI_ACT_ROOM_JOIN) && snapshot.room.assigned)return -EALREADY;
        if((r->action==APP_UI_ACT_ROOM_LEAVE || r->action==APP_UI_ACT_ROOM_SWITCH) && !snapshot.room.assigned)return -ESTALE;
        DeviceProductAction command={.type=DEVICE_ACTION_RAW_COMMAND};
        const char *operation=r->action==APP_UI_ACT_ROOM_CREATE?"create":r->action==APP_UI_ACT_ROOM_JOIN?"join":
            r->action==APP_UI_ACT_ROOM_SWITCH?"switch":"leave";
        int length=snprintf(command.raw_command,sizeof(command.raw_command),"room ui %llu %s %s%s%s%s%s",
            (unsigned long long)r->room_generation,expected[0]?expected:"-",operation,
            (r->action==APP_UI_ACT_ROOM_JOIN || r->action==APP_UI_ACT_ROOM_SWITCH)?" ":"",
            (r->action==APP_UI_ACT_ROOM_JOIN || r->action==APP_UI_ACT_ROOM_SWITCH)?r->text:"",
            r->secret[0]?" ":"",r->secret);
        if(length<0 || (size_t)length>=sizeof(command.raw_command))return -EINVAL;
        int result=app_control_submit(&command);model_erase(&command,sizeof(command));return result;
    }
    int release=r->action==APP_UI_ACT_HANGUP || r->action==APP_UI_ACT_REJECT ||
        r->action==APP_UI_ACT_ROOM_LEAVE || r->action==APP_UI_ACT_PTT_STOP ||
        r->action==APP_UI_ACT_AI_INTERRUPT;
    if(!snapshot.online && !release) return -ENETDOWN;
    /* Do not carry a no-op release over an offline wait into the next session. */
    if(!snapshot.online && release && snapshot.session==APP_UI_IDLE && r->action!=APP_UI_ACT_PTT_STOP) return 0;
    DeviceProductAction action={0};
    switch(r->action) {
    case APP_UI_ACT_AI_START: action.type=DEVICE_ACTION_START_AI; break;
    case APP_UI_ACT_AI_INTERRUPT: action.type=DEVICE_ACTION_INTERRUPT_AI; break;
    case APP_UI_ACT_AI_VISION:
        if(r->value!=0 && r->value!=1)return -EINVAL;
        if(snapshot.session!=APP_UI_AI || !snapshot.connected || !r->action_scope.media_generation)return -ESTALE;
        action.type=DEVICE_ACTION_RAW_COMMAND;
        copy(action.raw_command,sizeof(action.raw_command),r->value?"ai vision on":"ai vision off");break;
    case APP_UI_ACT_ACCEPT: action.type=DEVICE_ACTION_ACCEPT; break;
    case APP_UI_ACT_REJECT: action.type=DEVICE_ACTION_REJECT; break;
    case APP_UI_ACT_HANGUP: action.type=DEVICE_ACTION_HANGUP; break;
    case APP_UI_ACT_CALL: case APP_UI_ACT_WXCALL:
        if (!r->text[0] || r->index<0 || (r->video!=0 && r->video!=1)) return -EINVAL;
        action.type=r->action==APP_UI_ACT_CALL?DEVICE_ACTION_DIAL_CONTACT_INDEX:DEVICE_ACTION_DIAL_WX_INDEX;
        action.index=r->index; copy(action.target,sizeof(action.target),r->text);
        copy(action.call_type,sizeof(action.call_type),r->video?"video":"audio");
        pthread_mutex_lock(&model.lock);
        {
            int valid=model.state.bound && !model.contacts_blocked &&
                r->contact_owner_epoch==model.state.contact_owner_epoch;
            int result=valid?app_control_submit(&action):-ESTALE;
            pthread_mutex_unlock(&model.lock);
            return result;
        }
    case APP_UI_ACT_CONTACTS_REFRESH:
        action.type=DEVICE_ACTION_RAW_COMMAND; copy(action.raw_command,sizeof(action.raw_command),"contacts");
        { int rc=app_control_submit(&action); if(rc) return rc; }
        copy(action.raw_command,sizeof(action.raw_command),"wxcontacts"); break;
    case APP_UI_ACT_ROOM_CREATE: case APP_UI_ACT_ROOM_JOIN:
        if(r->secret[0] && !digits(r->secret,4)) return -EINVAL;
        if(r->action==APP_UI_ACT_ROOM_JOIN && !digits(r->text,6)) return -EINVAL;
        action.type=DEVICE_ACTION_RAW_COMMAND;
        if(r->action==APP_UI_ACT_ROOM_CREATE) snprintf(action.raw_command,sizeof(action.raw_command),"room create %s",r->secret);
        else snprintf(action.raw_command,sizeof(action.raw_command),"room join %s %s",r->text,r->secret);
        break;
    case APP_UI_ACT_ROOM_LEAVE: action.type=DEVICE_ACTION_RAW_COMMAND; copy(action.raw_command,sizeof(action.raw_command),"room leave"); break;
    case APP_UI_ACT_ROOM_SWITCH:return -EAGAIN; /* Wait for a checked assignment snapshot. */
    case APP_UI_ACT_ROOM_REFRESH:
        action.type=DEVICE_ACTION_RAW_COMMAND;copy(action.raw_command,sizeof(action.raw_command),"room refresh");break;
    case APP_UI_ACT_PTT_START:
        if(snapshot.session!=APP_UI_ROOM || !snapshot.connected ||
           !snapshot.room_id[0] || strcmp(snapshot.room_id,r->text)) return -ESTALE;
        if(snapshot.room.known && (!snapshot.room.foreground || snapshot.room.pending || !snapshot.room.connected))return -ESTALE;
        action.type=DEVICE_ACTION_ROOM_PTT_DOWN; break;
    case APP_UI_ACT_PTT_STOP: action.type=DEVICE_ACTION_ROOM_PTT_UP; break;
    default: return -EINVAL;
    }
    if(device_action_scope_sensitive(&action)) {
        int pending=action.type==DEVICE_ACTION_ACCEPT || action.type==DEVICE_ACTION_REJECT;
        uint64_t generation=r->action==APP_UI_ACT_AI_VISION?r->action_scope.media_generation:r->media_generation;
        uint64_t expected_generation=r->action==APP_UI_ACT_AI_VISION?snapshot.action_scope.media_generation:snapshot.media_generation;
        if(!device_action_scope_equal(&r->action_scope,&snapshot.action_scope) ||
           r->action_scope.pending!=(unsigned)pending ||
           (!pending && generation!=expected_generation))return -ESTALE;
        if(((r->action==APP_UI_ACT_AI_INTERRUPT || r->action==APP_UI_ACT_AI_VISION) && r->action_scope.kind!=DEVICE_BUSINESS_AI) ||
           ((r->action==APP_UI_ACT_ROOM_LEAVE || r->action==APP_UI_ACT_PTT_START) &&
            r->action_scope.kind!=DEVICE_BUSINESS_ROOM))return -ESTALE;
        DeviceActionScope scope=r->action_scope;
        scope.media_generation=pending?0:generation;
        if(device_action_scope_pack(&action,&scope))return -ESTALE;
    }
    int rc=app_control_submit(&action);
    model_erase(&action,sizeof(action)); return rc;
}
static int save_settings(int volume,int brightness) {
    int fd=openat(model.dirfd,"ui-settings.tmp",O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
    if(fd<0) return -errno;
    char data[64]; int n=snprintf(data,sizeof(data),"v1 %d %d\n",volume,brightness);
    size_t written=0;
    while(written<(size_t)n) {
        ssize_t count=write(fd,data+written,(size_t)n-written);
        if(count<0 && errno==EINTR) continue;
        if(count<=0) break;
        written+=(size_t)count;
    }
    int ok=written==(size_t)n && fsync(fd)==0;
    if(close(fd)) ok=0;
    if(ok && renameat(model.dirfd,"ui-settings.tmp",model.dirfd,"ui-settings")==0) return fsync(model.dirfd)?-errno:0;
    unlinkat(model.dirfd,"ui-settings.tmp",0); return -EIO;
}
static int save_expression(const char *key,int variant) {
    int fd=openat(model.dirfd,"ui-expression.tmp",O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
    if(fd<0) return -errno;
    char data[64]; int n=snprintf(data,sizeof(data),"v1 %s %d\n",key,variant);
    size_t written=0;
    while(written<(size_t)n) {
        ssize_t count=write(fd,data+written,(size_t)n-written);
        if(count<0 && errno==EINTR) continue;
        if(count<=0) break;
        written+=(size_t)count;
    }
    int ok=written==(size_t)n && fsync(fd)==0;
    if(close(fd)) ok=0;
    if(ok && renameat(model.dirfd,"ui-expression.tmp",model.dirfd,"ui-expression")==0) return fsync(model.dirfd)?-errno:0;
    unlinkat(model.dirfd,"ui-expression.tmp",0); return -EIO;
}
static int monitor_cooldown_valid(unsigned value){return value==30 || value==60 || value==120;}
static int save_monitor(unsigned cooldown,int speech,int enabled) {
    if(enabled && !model.monitor_identity[0])return -EINVAL;
    int fd=openat(model.dirfd,"monitor-settings.tmp",O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
    if(fd<0)return -errno;
    char data[96];int n=snprintf(data,sizeof(data),"v3 %u %d %s\n",cooldown,speech,
                                  enabled?model.monitor_identity:"-");size_t written=0;
    while(written<(size_t)n) {
        ssize_t count=write(fd,data+written,(size_t)n-written);
        if(count<0 && errno==EINTR)continue;
        if(count<=0)break;
        written+=(size_t)count;
    }
    int ok=written==(size_t)n && !fsync(fd);if(close(fd))ok=0;
    if(ok && !renameat(model.dirfd,"monitor-settings.tmp",model.dirfd,"monitor-settings"))return fsync(model.dirfd)?-errno:0;
    unlinkat(model.dirfd,"monitor-settings.tmp",0);return -EIO;
}
/* monitor_lock serializes UI/CLI confirmation and background preferences. A
 * failed fsync may follow a successful rename, so the cached disk state becomes
 * unknown and the worker must retry even when the user's choice is unchanged. */
static int commit_monitor(const AppRecognitionSnapshot *state,int enabled) {
    int result=save_monitor(state->cooldown_seconds,!!state->speech_enabled,enabled);
    if(result){model.monitor_saved_enabled=-1;return -EIO;}
    model.monitor_saved_cooldown=state->cooldown_seconds;
    model.monitor_saved_speech=!!state->speech_enabled;model.monitor_saved_enabled=enabled;
    return 0;
}
int app_model_set_monitor_enabled(int enabled) {
    if(enabled!=0 && enabled!=1)return -EINVAL;
    /* Closing the microphone must not wait behind a preference fsync. Repeat
     * after acquiring the serialization lock so an earlier ON cannot win. */
    int result=enabled?0:app_recognition_set_enabled(0);
    if(result)return result;
    pthread_mutex_lock(&model.monitor_lock);
    AppRecognitionSnapshot *state=NULL;
    if(!enabled && (result=app_recognition_set_enabled(0)))goto finished;
    if(model.dirfd<0){result=-EIO;goto finished;}
    if(enabled) {
        pthread_mutex_lock(&model.lock);
        int bound=model.state.bound;
        pthread_mutex_unlock(&model.lock);
        if(!bound || atomic_load(&model.monitor_binding_reset)){result=-ENETDOWN;goto finished;}
        if(app_identity_fingerprint(model.dirfd,model.monitor_identity)){result=-EIO;goto finished;}
    }
    state=malloc(sizeof(*state));if(!state){result=-ENOMEM;goto finished;}
    result=app_recognition_snapshot(state);if(result)goto finished;
    if(!monitor_cooldown_valid(state->cooldown_seconds)){result=-EINVAL;goto finished;}
    result=commit_monitor(state,enabled);
    if(result) {
        /* ON may have reached rename before a directory-fsync failure. Do not
         * leave an unconfirmed request as the next boot's microphone choice. */
        if(enabled && !state->requested_enabled)(void)commit_monitor(state,0);
        goto finished;
    }
    if(enabled) {
        result=app_recognition_set_enabled(1);
        if(result) {
            (void)app_recognition_set_enabled(0);
            if(commit_monitor(state,0))result=-EIO;
        }
    }
finished:
    if(state){model_erase(state,sizeof(*state));free(state);}
    pthread_mutex_unlock(&model.monitor_lock);return result;
}
static void load_monitor(void) {
    unsigned cooldown=60;int speech=0,enabled=0,rewrite=0;
    model.monitor_identity[0]=0;
    int fd=openat(model.dirfd,"monitor-settings",O_RDONLY|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW);
    if(fd>=0) {
        char data[96]={0},tag[65],extra;unsigned value;int voice,monitor;struct stat st;
        if(!fstat(fd,&st) && S_ISREG(st.st_mode) && st.st_uid==geteuid() && !(st.st_mode&077) &&
           st.st_nlink==1 && st.st_size>0 && st.st_size<(off_t)sizeof(data)) {
            ssize_t n=read(fd,data,sizeof(data)-1);
            if(n==st.st_size && !memchr(data,0,(size_t)n) &&
               sscanf(data,"v3 %u %d %64s %c",&value,&voice,tag,&extra)==3 &&
               monitor_cooldown_valid(value) && (voice==0 || voice==1)) {
                cooldown=value;speech=voice;
                if(strcmp(tag,"-")) {
                    enabled=model.state.bound && !app_identity_fingerprint(model.dirfd,model.monitor_identity) &&
                        !strcmp(tag,model.monitor_identity);
                    if(!enabled){rewrite=1;model.monitor_identity[0]=0;}
                }
            } else if(n==st.st_size && sscanf(data,"v2 %u %d %d %c",&value,&voice,&monitor,&extra)==3 &&
               monitor_cooldown_valid(value) && (voice==0 || voice==1) && (monitor==0 || monitor==1)) {
                /* v2 recorded no owner for its microphone permission. */
                cooldown=value;speech=voice;rewrite=1;
            } else if(n==st.st_size && sscanf(data,"v1 %u %d %c",&value,&voice,&extra)==2 &&
                      monitor_cooldown_valid(value) && (voice==0 || voice==1)) {
                /* Older releases never stored a monitoring choice. */
                cooldown=value;speech=voice;rewrite=1;
            }
        }
        close(fd);
    }
    unlinkat(model.dirfd,"monitor-settings.tmp",0);
    (void)app_recognition_set_cooldown(cooldown);
    (void)app_recognition_set_speech_enabled(speech);
    /* Restore the user's choice, not transient service availability. No audio
     * can be collected before the authenticated recognition runtime is ready.
     * A removed identity must never reactivate the former owner's choice. */
    (void)app_recognition_set_enabled(model.state.bound?enabled:0);
    model.monitor_saved_cooldown=cooldown;model.monitor_saved_speech=speech;
    model.monitor_saved_enabled=rewrite?-1:enabled;
}
/* A new grant can reuse both the old device ID and its key. Commit the
 * revocation before the identity adapter can persist/acknowledge that grant;
 * the MQTT notification itself must never wait on storage. */
int app_model_prepare_identity_save(void) {
    if(!atomic_load(&model.monitor_binding_reset))return 0;
    pthread_mutex_lock(&model.monitor_lock);
    int result=0;
    if(model.monitor_saved_enabled!=0) {
        result=save_monitor(model.monitor_saved_cooldown,model.monitor_saved_speech,0);
        model.monitor_saved_enabled=result?-1:0;
    }
    if(!result)model.monitor_identity[0]=0;
    pthread_mutex_unlock(&model.monitor_lock);
    if(!result)result=app_wakeword_prepare_binding(model.dirfd);
    return result;
}
static void monitor_preferences_tick(void) {
    pthread_mutex_lock(&model.monitor_lock);
    AppRecognitionSnapshot *state=malloc(sizeof(*state));
    if(!state){pthread_mutex_unlock(&model.monitor_lock);return;}
    /* Snapshot only after taking the same lock as the confirmed switch API;
     * an older worker snapshot cannot overwrite a newly committed OFF. */
    if(!app_recognition_snapshot(state) && monitor_cooldown_valid(state->cooldown_seconds) &&
       (state->cooldown_seconds!=model.monitor_saved_cooldown || state->speech_enabled!=model.monitor_saved_speech ||
        state->requested_enabled!=model.monitor_saved_enabled)) {
        (void)commit_monitor(state,!!state->requested_enabled && !atomic_load(&model.monitor_binding_reset));
    }
    model_erase(state,sizeof(*state));free(state);
    pthread_mutex_unlock(&model.monitor_lock);
}
static void recognition_status_json(cJSON *root,int full) {
    AppRecognitionSnapshot *s=malloc(sizeof(*s));
    if(!s)return;
    if(app_recognition_snapshot(s)){free(s);return;}
    cJSON *o=cJSON_AddObjectToObject(root,"recognition");
    if(!o){free(s);return;}
    cJSON_AddNumberToObject(o,"revision",(double)s->revision);
    cJSON_AddNumberToObject(o,"binding_epoch",(double)s->binding_epoch);
    cJSON_AddNumberToObject(o,"capture_epoch",(double)s->capture_epoch);
    cJSON_AddNumberToObject(o,"sample_end",(double)s->sample_end);
    cJSON_AddNumberToObject(o,"state",s->state);
    cJSON_AddBoolToObject(o,"enabled",s->enabled);
    cJSON_AddBoolToObject(o,"requested_enabled",s->requested_enabled);
    cJSON_AddNumberToObject(o,"cooldown_seconds",s->cooldown_seconds);
    cJSON_AddNumberToObject(o,"cooldown_remaining_ms",s->cooldown_remaining_ms);
    cJSON_AddBoolToObject(o,"speech_enabled",s->speech_enabled);
    cJSON_AddBoolToObject(o,"speech_playing",s->speech_playing);
    cJSON_AddBoolToObject(o,"speech_available",s->speech_available);
    cJSON_AddStringToObject(o,"speech_error",s->speech_error);
    cJSON_AddBoolToObject(o,"runtime_active",s->runtime_active);
    cJSON_AddBoolToObject(o,"configured",s->configured);
    cJSON_AddBoolToObject(o,"config_valid",s->config_valid);
    cJSON_AddBoolToObject(o,"effective_enabled",s->effective_enabled);
    cJSON_AddBoolToObject(o,"aed_ready",s->aed_ready);
    cJSON_AddBoolToObject(o,"automatic_supported",s->automatic_supported);
    cJSON_AddNumberToObject(o,"cap_samples",s->cap_samples);
    cJSON_AddNumberToObject(o,"active_tasks",s->active_tasks);
    cJSON_AddNumberToObject(o,"preroll_ms",s->preroll_ms);
    cJSON_AddNumberToObject(o,"event_ms",s->event_ms);
    cJSON_AddNumberToObject(o,"tail_remaining_ms",s->tail_remaining_ms);
    cJSON_AddNumberToObject(o,"gaps",(double)s->gaps);
    cJSON_AddNumberToObject(o,"dropped_samples",(double)s->dropped_samples);
    cJSON_AddNumberToObject(o,"remaining",(double)s->remaining);
    cJSON_AddStringToObject(o,"status",s->status);
    cJSON_AddStringToObject(o,"error",s->error);
    cJSON_AddStringToObject(o,"event_id",s->event_id);
    if(full) {
        cJSON_AddStringToObject(o,"trigger",s->trigger);
        cJSON_AddNumberToObject(o,"segment_index",s->segment_index);
        cJSON_AddNumberToObject(o,"pending_segments",s->pending_segments);
        cJSON_AddBoolToObject(o,"bcd_available",s->bcd_available);
        cJSON_AddNumberToObject(o,"detector_error",s->detector_error);
        cJSON_AddBoolToObject(o,"aed_event",s->aed_event);
        cJSON_AddBoolToObject(o,"aed_loud",s->aed_loud);
        cJSON_AddNumberToObject(o,"rms_dbfs",s->rms_dbfs);
        cJSON_AddNumberToObject(o,"aed_db",s->aed_db);
        cJSON_AddStringToObject(o,"device_hint",s->device_hint);
        cJSON_AddStringToObject(o,"schemes",s->schemes);
        cJSON_AddNumberToObject(o,"config_revision",(double)s->config_revision);
        cJSON_AddNumberToObject(o,"monthly_limit",(double)s->monthly_limit);
        cJSON_AddNumberToObject(o,"used",(double)s->used);
        cJSON_AddNumberToObject(o,"last_http_status",s->last_http_status);
        cJSON_AddNumberToObject(o,"last_code",s->last_code);
        cJSON *tasks=cJSON_AddArrayToObject(o,"tasks");
        for(unsigned i=0;tasks && i<s->task_count && i<APP_RECOGNITION_MAX_TASKS;++i) {
            const AppRecognitionTaskSummary *t=&s->tasks[i];cJSON *item=cJSON_CreateObject();
            if(!item)break;
            cJSON_AddStringToObject(item,"request_id",t->request_id);
            cJSON_AddStringToObject(item,"event_id",t->event_id);
            cJSON_AddStringToObject(item,"status",t->status);
            cJSON_AddNumberToObject(item,"segment_index",t->segment_index);
            cJSON_AddNumberToObject(item,"status_revision",(double)t->status_revision);
            cJSON_AddBoolToObject(item,"terminal",t->terminal);cJSON_AddItemToArray(tasks,item);
        }
        if(s->has_current_task) {
            const AppRecognitionTask *t=&s->current_task;
            cJSON *task=cJSON_AddObjectToObject(o,"current_task");
            if(task) {
                cJSON_AddStringToObject(task,"request_id",t->request_id);
                cJSON_AddStringToObject(task,"event_id",t->event_id);
                cJSON_AddStringToObject(task,"status",t->status);
                cJSON_AddStringToObject(task,"error",t->error);
                cJSON_AddNumberToObject(task,"status_revision",(double)t->status_revision);
                cJSON_AddNumberToObject(task,"config_revision",(double)t->config_revision);
                cJSON_AddNumberToObject(task,"sample_start",(double)t->sample_start);
                cJSON_AddNumberToObject(task,"sample_end",(double)t->sample_end);
                cJSON_AddNumberToObject(task,"segment_index",t->segment_index);
                cJSON_AddNumberToObject(task,"submission",t->submission);
                cJSON_AddNumberToObject(task,"http_status",t->http_status);
                cJSON_AddNumberToObject(task,"upload_bytes",(double)t->upload_bytes);
                cJSON_AddNumberToObject(task,"upload_total",(double)t->upload_total);
                cJSON_AddBoolToObject(task,"terminal",t->terminal);
                cJSON *results=cJSON_AddArrayToObject(task,"results");
                for(unsigned i=0;results && i<t->result_count && i<APP_RECOGNITION_MAX_RESULTS;++i) {
                    const AppRecognitionResult *r=&t->results[i];cJSON *item=cJSON_CreateObject();
                    if(!item)break;
                    cJSON_AddStringToObject(item,"scheme",r->scheme_name);
                    cJSON_AddStringToObject(item,"scheme_id",r->scheme_id);
                    cJSON_AddStringToObject(item,"item_id",r->item_id);
                    cJSON_AddStringToObject(item,"status",r->status);
                    cJSON_AddNumberToObject(item,"order",r->order);
                    cJSON_AddStringToObject(item,"output_mode",r->output_mode);
                    cJSON_AddStringToObject(item,"summary",r->summary);
                    cJSON_AddStringToObject(item,"uncertainty",r->uncertainty);
                    cJSON_AddStringToObject(item,"details",r->details);
                    cJSON_AddStringToObject(item,"speech_status",r->speech_status);
                    cJSON_AddStringToObject(item,"error",r->error);
                    cJSON_AddStringToObject(item,"speech_error",r->speech_error);
                    if(r->has_alarm)cJSON_AddBoolToObject(item,"alarm",r->alarm);
                    else cJSON_AddNullToObject(item,"alarm");
                    cJSON *labels=cJSON_AddArrayToObject(item,"labels");
                    for(unsigned j=0;labels && j<r->label_count && j<APP_RECOGNITION_MAX_LABELS;++j)
                        cJSON_AddItemToArray(labels,cJSON_CreateString(r->labels[j]));
                    cJSON_AddItemToArray(results,item);
                }
            }
        }
    }
    model_erase(s,sizeof(*s));free(s);
}
static void wakeword_status_json(cJSON *root) {
    AppWakewordSnapshot s={0};app_wakeword_snapshot(&s);
    cJSON *o=cJSON_AddObjectToObject(root,"wakeword");if(!o)return;
    cJSON_AddBoolToObject(o,"requested",s.requested);
    cJSON_AddBoolToObject(o,"ready",s.ready);
    cJSON_AddBoolToObject(o,"subscribed",s.subscribed);
    cJSON_AddNumberToObject(o,"sensitivity",s.sensitivity);
    cJSON_AddNumberToObject(o,"threshold",s.threshold);
    cJSON_AddNumberToObject(o,"state",s.state);
    cJSON_AddNumberToObject(o,"error",s.error);
    cJSON_AddNumberToObject(o,"score",s.score);
    cJSON_AddNumberToObject(o,"max_score",s.max_score);
    cJSON_AddNumberToObject(o,"pcm_peak",s.pcm_peak);
    cJSON_AddNumberToObject(o,"pcm_rms",s.pcm_rms);
    cJSON_AddNumberToObject(o,"input_min",s.input_min);
    cJSON_AddNumberToObject(o,"input_max",s.input_max);
    cJSON_AddNumberToObject(o,"valid_samples",(double)s.valid_samples);
    cJSON_AddNumberToObject(o,"inferences",(double)s.inferences);
    cJSON_AddNumberToObject(o,"triggered",(double)s.triggered);
    cJSON_AddNumberToObject(o,"rejected",(double)s.rejected);
    cJSON_AddNumberToObject(o,"gaps",(double)s.gaps);
    cJSON_AddNumberToObject(o,"inference_total_us",(double)s.inference_total_us);
    cJSON_AddNumberToObject(o,"inference_max_us",(double)s.inference_max_us);
    cJSON_AddNumberToObject(o,"arena_used",(double)s.arena_used);
    cJSON_AddNumberToObject(o,"arena_capacity",(double)s.arena_capacity);
}
static int local_control(const char *line,cJSON *reply) {
    int result=0,handled=1;
    if(!strcmp(line,"wakeword status")){wakeword_status_json(reply);}
    else if(!strcmp(line,"wakeword on") || !strcmp(line,"wakeword medium"))
        result=app_wakeword_set_sensitivity(APP_WAKEWORD_SENSITIVITY_MEDIUM);
    else if(!strcmp(line,"wakeword high"))result=app_wakeword_set_sensitivity(APP_WAKEWORD_SENSITIVITY_HIGH);
    else if(!strcmp(line,"wakeword low"))result=app_wakeword_set_sensitivity(APP_WAKEWORD_SENSITIVITY_LOW);
    else if(!strcmp(line,"wakeword off"))result=app_wakeword_set_sensitivity(APP_WAKEWORD_SENSITIVITY_OFF);
    else if(!strcmp(line,"recognition status")){recognition_status_json(reply,1);}
    else if(!strcmp(line,"recognition on"))result=app_model_set_monitor_enabled(1);
    else if(!strcmp(line,"recognition off"))result=app_model_set_monitor_enabled(0);
    else if(!strcmp(line,"recognition refresh"))app_recognition_refresh();
    else if(!strcmp(line,"recognition speech on"))result=app_recognition_set_speech_enabled(1);
    else if(!strcmp(line,"recognition speech off"))result=app_recognition_set_speech_enabled(0);
    else if(!strcmp(line,"recognition replay"))result=app_recognition_replay();
    else if(!strcmp(line,"recognition cooldown 30"))result=app_recognition_set_cooldown(30);
    else if(!strcmp(line,"recognition cooldown 60"))result=app_recognition_set_cooldown(60);
    else if(!strcmp(line,"recognition cooldown 120"))result=app_recognition_set_cooldown(120);
    else if(!strcmp(line,"ai vision on") || !strcmp(line,"ai vision off")) {
        AppUiSnapshot state;app_ui_snapshot(&state);
        AppUiRequest request={.action=APP_UI_ACT_AI_VISION,.value=!strcmp(line,"ai vision on"),.action_scope=state.action_scope};
        result=app_ui_submit(&request);
    }
    else if(!strcmp(line,"microphone off") || !strcmp(line,"microphone on") ||
            !strcmp(line,"camera off") || !strcmp(line,"camera on")) {
        AppUiSnapshot state;app_ui_snapshot(&state);
        AppUiRequest request={.action=!strncmp(line,"camera ",7)?APP_UI_ACT_CAMERA_MUTE:APP_UI_ACT_MICROPHONE_MUTE,
            .value=strstr(line," off")!=NULL,.media_generation=state.media_generation};
        result=queue_mute(&request);
    } else handled=0;
    if(!handled)return 0;
    cJSON_AddBoolToObject(reply,"accepted",!result);
    if(result)cJSON_AddNumberToObject(reply,"error_code",result);
    else cJSON_AddStringToObject(reply,"state","queued");
    return 1;
}
static void write_status(cJSON *root) {
    AppUiSnapshot state; app_ui_snapshot(&state);
    wakeword_status_json(root);
    AppNetworkSnapshot network; memset(&network,0,sizeof(network));
    app_network_snapshot(&network);
    cJSON_AddNumberToObject(root,"ui_phase",state.phase);
    cJSON_AddBoolToObject(root,"online",state.online);
    cJSON_AddBoolToObject(root,"bound",state.bound);
    cJSON_AddNumberToObject(root,"session",state.session);
    cJSON_AddBoolToObject(root,"incoming",state.incoming);
    cJSON_AddBoolToObject(root,"connected",state.connected);
    cJSON_AddNumberToObject(root,"media_generation",(double)state.media_generation);
    cJSON_AddBoolToObject(root,"microphone_muted",state.microphone_muted);
    cJSON_AddBoolToObject(root,"camera_muted",state.camera_muted);
    cJSON_AddBoolToObject(root,"ai_vision_enabled",state.ai_vision_enabled);
    cJSON_AddNumberToObject(root,"volume",state.volume);
    cJSON_AddNumberToObject(root,"brightness",state.brightness);
    cJSON *room=cJSON_AddObjectToObject(root,"room");
    if(room) {
        cJSON_AddBoolToObject(room,"known",state.room.known);
        cJSON_AddBoolToObject(room,"assigned",state.room.assigned);
        cJSON_AddStringToObject(room,"code",state.room.code);
        cJSON_AddNumberToObject(room,"action_generation",(double)state.room.action_generation);
        cJSON_AddNumberToObject(room,"phase",state.room.phase);
        cJSON_AddBoolToObject(room,"foreground",state.room.foreground);
        cJSON_AddBoolToObject(room,"connected",state.room.connected);
        cJSON_AddBoolToObject(room,"talking",state.room.talking);
        cJSON_AddBoolToObject(room,"pending",state.room.pending);
        cJSON_AddNumberToObject(room,"error_code",state.room.error_code);
        cJSON_AddStringToObject(room,"status",state.room.status);
        cJSON_AddStringToObject(room,"error",state.room.error);
        cJSON_AddNumberToObject(room,"total_members",state.room.total_members);
        cJSON_AddBoolToObject(room,"members_truncated",state.room.members_truncated);
        cJSON *members=cJSON_AddArrayToObject(room,"members");
        for(int i=0;members && i<state.room.member_count && i<APP_UI_ROOM_MEMBERS_MAX;++i) {
            const AppUiRoomMember *in=&state.room.members[i];cJSON *item=cJSON_CreateObject();
            if(!item)break;
            cJSON_AddStringToObject(item,"id",in->id);cJSON_AddStringToObject(item,"name",in->name);
            cJSON_AddNumberToObject(item,"online",in->online);
            cJSON_AddBoolToObject(item,"speaking",in->speaking);cJSON_AddBoolToObject(item,"is_self",in->is_self);
            cJSON_AddItemToArray(members,item);
        }
    }
    cJSON_AddStringToObject(root,"expression_key",state.expression_key);
    /* Caption diagnostics expose role/size, never the private conversation. */
    cJSON_AddNumberToObject(root,"ai_session_epoch",(double)state.ai_session_epoch);
    cJSON_AddNumberToObject(root,"ai_caption_speaker",state.ai_speaker);
    cJSON_AddNumberToObject(root,"ai_caption_bytes",strlen(state.ai_text));
    pthread_mutex_lock(&model.lock);
    unsigned caption_pending=model.caption_count,caption_dropped=model.caption_dropped;
    Rv1106PlaybackClock playback=model.playback_clock;
    int playback_result=model.playback_result;
    pthread_mutex_unlock(&model.lock);
    cJSON_AddNumberToObject(root,"ai_caption_pending",caption_pending);
    cJSON_AddNumberToObject(root,"ai_caption_dropped",caption_dropped);
    cJSON_AddBoolToObject(root,"ai_playback_valid",!playback_result && playback.valid);
    cJSON_AddNumberToObject(root,"ai_playback_result",playback_result);
    cJSON_AddNumberToObject(root,"ai_playback_business",playback.business);
    cJSON_AddNumberToObject(root,"ai_playback_generation",(double)playback.generation);
    cJSON_AddNumberToObject(root,"ai_playback_epoch",(double)playback.epoch);
    cJSON_AddNumberToObject(root,"ai_playback_pts",playback.consumed_end_ms);
    cJSON_AddNumberToObject(root,"ai_playback_submitted_pts",playback.submitted_end_ms);
    cJSON_AddNumberToObject(root,"ai_playback_queued_ms",playback.queued_ms);
    cJSON_AddNumberToObject(root,"expression_variant",state.expression_variant);
    cJSON_AddBoolToObject(root,"wifi_has_ip",network.has_ip);
    cJSON_AddBoolToObject(root,"wifi_connecting",network.connecting);
    cJSON_AddBoolToObject(root,"wifi_automatic_connecting",network.automatic_connecting);
    cJSON_AddBoolToObject(root,"wifi_scanning",network.scanning);
    cJSON_AddNumberToObject(root,"wifi_ap_count",network.ap_count);
    cJSON_AddStringToObject(root,"wifi_ip",network.ipv4);
    /* Fixed backend diagnostics make an authentication error distinguishable
     * from a DHCP failure without ever exposing the configured password. */
    cJSON_AddStringToObject(root,"wifi_ssid",network.current_ssid);
    cJSON_AddStringToObject(root,"wifi_status",network.status);
    cJSON_AddStringToObject(root,"wifi_error",network.error);
    recognition_status_json(root,0);
    VisionMonitorSnapshot vision;
    AppVisionAlarmSnapshot alarm;
    vision_monitor_snapshot(&vision);
    app_model_vision_alarm_snapshot(&alarm);
    cJSON *video_monitor=cJSON_AddObjectToObject(root,"video_monitor");
    if (video_monitor) {
        cJSON_AddBoolToObject(video_monitor,"enabled",vision.enabled);
        cJSON_AddNumberToObject(video_monitor,"state",vision.state);
        cJSON_AddNumberToObject(video_monitor,"frames",(double)vision.frames);
        cJSON_AddNumberToObject(video_monitor,"flame_candidate_percent",vision.flame_candidate_percent);
        cJSON_AddNumberToObject(video_monitor,"flame_evidence_percent",vision.flame_evidence_percent);
        cJSON_AddNumberToObject(video_monitor,"flame_alarm_frames",vision.flame_alarm_frames);
        cJSON_AddNumberToObject(video_monitor,"flame_motion_frames",(double)vision.flame_motion_frames);
        cJSON_AddNumberToObject(video_monitor,"flame_evidence_frames",(double)vision.flame_evidence_frames);
        cJSON_AddNumberToObject(video_monitor,"flame_confirmed_frames",(double)vision.flame_confirmed_frames);
        cJSON_AddBoolToObject(video_monitor,"flame_detected",vision.flame_detected);
        cJSON_AddBoolToObject(video_monitor,"flame_confirmed",vision.flame_confirmed);
        cJSON_AddBoolToObject(video_monitor,"fall_suspected",vision.fall_suspected);
        cJSON_AddBoolToObject(video_monitor,"fall_confirmed",vision.fall_confirmed);
        cJSON_AddBoolToObject(video_monitor,"alarm_armed",alarm.armed);
        cJSON_AddNumberToObject(video_monitor,"alarm_status",alarm.status);
        cJSON_AddNumberToObject(video_monitor,"alarm_kind",alarm.kind);
    }
    /* Read-only upstream counters. SDK acceptance does not prove remote
     * delivery/decoding; per-peer sends require a stable subscriber count. */
    StreamServiceStats stream_stats;
    stream_service_get_stats(&stream_stats);
    cJSON *stream=cJSON_AddObjectToObject(root,"stream");
    if(stream) {
        cJSON_AddBoolToObject(stream,"service_active",stream_stats.service_active);
#define STREAM_NUMBER(key) cJSON_AddNumberToObject(stream,#key,(double)stream_stats.key)
        STREAM_NUMBER(media_generation);
        STREAM_NUMBER(connection_count);
        STREAM_NUMBER(audio_subscriber_count);
        STREAM_NUMBER(video_subscriber_count);
        STREAM_NUMBER(source_audio_packets);
        STREAM_NUMBER(source_video_packets);
        STREAM_NUMBER(accepted_audio_sends);
        STREAM_NUMBER(accepted_video_sends);
        STREAM_NUMBER(busy_audio_sends);
        STREAM_NUMBER(busy_video_sends);
        STREAM_NUMBER(failed_audio_sends);
        STREAM_NUMBER(failed_video_sends);
        STREAM_NUMBER(skipped_audio_sends);
        STREAM_NUMBER(skipped_video_sends);
        STREAM_NUMBER(last_source_video_monotonic_ms);
#undef STREAM_NUMBER
    }
#ifdef APP_WITH_UI
    AppVideoStats video;
    if(!app_video_stats(&video)) {
        cJSON_AddBoolToObject(root,"video_active",video.active);
        cJSON_AddBoolToObject(root,"video_valid",video.latest.valid);
        cJSON_AddNumberToObject(root,"video_frames_decoded",(double)video.decoded);
        cJSON_AddNumberToObject(root,"video_frames_published",(double)video.published);
        cJSON_AddNumberToObject(root,"video_decode_errors",(double)video.decode_errors);
        cJSON_AddNumberToObject(root,"video_oversized",(double)video.oversized);
        cJSON_AddNumberToObject(root,"video_expired",(double)video.expired);
        cJSON_AddNumberToObject(root,"video_replaced",(double)video.replaced);
        cJSON_AddNumberToObject(root,"video_source_width",video.latest.source_width);
        cJSON_AddNumberToObject(root,"video_source_height",video.latest.source_height);
        cJSON_AddNumberToObject(root,"video_rotation_cw",video.latest.rotation_cw);
        cJSON_AddNumberToObject(root,"video_content_width",video.latest.width);
        cJSON_AddNumberToObject(root,"video_content_height",video.latest.height);
        cJSON_AddNumberToObject(root,"video_fit",video.latest.fit);
        cJSON_AddNumberToObject(root,"video_input_frames",video.input_calls);
        cJSON_AddNumberToObject(root,"video_input_session_frames",video.input_session_calls);
        cJSON_AddNumberToObject(root,"video_input_source_pts",video.input_last_timestamp_ms);
        cJSON_AddNumberToObject(root,"video_input_last_bytes",video.input_last_length);
        cJSON *gap_histogram=cJSON_AddArrayToObject(root,"video_input_gap_histogram");
        for(unsigned i=0;gap_histogram && i<5;++i)
            cJSON_AddItemToArray(gap_histogram,cJSON_CreateNumber(video.input_gap_histogram[i]));
        cJSON_AddNumberToObject(root,"video_epoch",(double)video.latest.epoch);
        cJSON_AddNumberToObject(root,"video_generation",(double)video.latest.generation);
        cJSON_AddNumberToObject(root,"video_input_last_ms32",video.input_last_ms32);
        cJSON_AddNumberToObject(root,"video_input_gap_max_ms",video.input_gap_max_ms);
        cJSON_AddNumberToObject(root,"video_busy_dropped",video.busy_dropped);
        cJSON_AddNumberToObject(root,"video_queue_depth",video.queue_depth);
        cJSON_AddNumberToObject(root,"video_queue_highwater",video.queue_highwater);
        cJSON_AddNumberToObject(root,"video_queue_wait_max_ms",video.queue_wait_max_ms);
        cJSON_AddNumberToObject(root,"video_queue_late_drops",(double)video.queue_late_drops);
        cJSON_AddNumberToObject(root,"video_submitted",(double)video.submitted);
        cJSON_AddNumberToObject(root,"video_stale",(double)video.stale);
        cJSON_AddNumberToObject(root,"video_decode_attempts",(double)video.decode_attempts);
        cJSON_AddNumberToObject(root,"video_decode_us_total",(double)video.decode_us_total);
        cJSON_AddNumberToObject(root,"video_decode_us_max",(double)video.decode_us_max);
        cJSON_AddNumberToObject(root,"video_fit_frames",(double)video.fit_frames);
        cJSON_AddNumberToObject(root,"video_fit_us_total",(double)video.fit_us_total);
        cJSON_AddNumberToObject(root,"video_fit_us_max",(double)video.fit_us_max);
        cJSON_AddNumberToObject(root,"video_sequence",(double)video.latest.sequence);
        cJSON_AddNumberToObject(root,"video_fps_limit",video.fps);
        cJSON_AddNumberToObject(root,"video_rga_frames",(double)video.rga_frames);
        cJSON_AddNumberToObject(root,"video_rga_failures",(double)video.rga_failures);
        cJSON_AddNumberToObject(root,"video_rga_backend",video.rga_backend);
    }
#endif
}
static void mute_tick(void) {
    for(unsigned i=0;i<MUTE_QUEUE_CAPACITY;++i) {
        PendingMute item;
        pthread_mutex_lock(&model.lock);
        if(!model.mute_count) {pthread_mutex_unlock(&model.lock);break;}
        item=model.mute_queue[model.mute_head];
        model_erase(&model.mute_queue[model.mute_head],sizeof(item));
        model.mute_head=(model.mute_head+1u)%MUTE_QUEUE_CAPACITY;--model.mute_count;
        pthread_mutex_unlock(&model.lock);
        int result=rv1106_media_set_mute(item.business,item.generation,item.mask,item.muted);
        if(result) {
            pthread_mutex_lock(&model.lock);++model.mute_rejected;
            if(item.generation==model.state.media_generation &&
               item.business==call_business(model.state.session)) {
                copy(model.state.error,sizeof(model.state.error),"媒体控制失败，请重试");
                ++model.state.revision;
            }
            pthread_mutex_unlock(&model.lock);
        }
    }
    Rv1106MuteSnapshot state={0};
    if(rv1106_media_mute_snapshot(&state))return;
    pthread_mutex_lock(&model.lock);
    unsigned expected=call_business(model.state.session);
    if(!expected || expected!=state.business)memset(&state,0,sizeof(state));
    if(model.state.media_generation!=state.media_generation ||
       model.state.microphone_muted!=state.microphone_muted ||
       model.state.camera_muted!=state.camera_muted) {
        model.state.media_generation=state.media_generation;
        model.state.microphone_muted=state.microphone_muted;
        model.state.camera_muted=state.camera_muted;++model.state.revision;
    }
    pthread_mutex_unlock(&model.lock);
}
static void observed_runtime_authenticated(const DeviceObservedRuntime *runtime) {
    int replaced_binding=0;
    pthread_mutex_lock(&model.lock);
    if(strcmp(model.binding_device,runtime->device_id?runtime->device_id:"")) {
        if(model.binding_device[0]) {
            atomic_store(&model.monitor_binding_reset,1);replaced_binding=1;
            revoke_contacts_locked();
        }
        ++model.binding_epoch;
        copy(model.binding_device,sizeof(model.binding_device),runtime->device_id);
    }
    if(!model.binding_epoch)model.binding_epoch=1;
    model.contacts_blocked=0;
    model.wechat_checked=0;
    ++model.state.revision;
    model.room_visibility_dirty=1;++model.room_visibility_serial;
    uint64_t epoch=model.binding_epoch;
    atomic_store(&model.binding_invalid,0);
    pthread_mutex_unlock(&model.lock);
    /* A replacement identity can arrive without an explicit unbind notice.
     * Revoke local wake permission too; first/same-identity authentication
     * preserves the preference already checked against identity.json. */
    if(replaced_binding)app_wakeword_invalidate_binding();
    app_wakeword_binding_authenticated();
    /* This is the orderly product-control runtime boundary, not the MQTT
     * invalidation callback. Clear the former binding's saved choice before
     * starting a different binding. First authentication after process start
     * deliberately preserves the preference loaded from its existing identity. */
    if(atomic_exchange(&model.monitor_binding_reset,0)) {
        int reset=app_model_set_monitor_enabled(0);
        if(reset) {
            atomic_store(&model.monitor_binding_reset,1);
            fprintf(stderr,"[recognition] binding preference reset not saved (%d); runtime remains stopped\n",reset);
            return;
        }
    }
    AppRecognitionRuntimeConfig config={.server=runtime->recognition_server,
        .device_id=runtime->device_id,.mqtt_token=runtime->mqtt_token,
        .ca_file=runtime->ca_file,.binding_epoch=epoch};
    int result=app_recognition_runtime_start(&config);
    if(result)fprintf(stderr,"[recognition] runtime unavailable (%d); RTC remains available\n",result);
}
static void observed_binding_invalidated(void) {
    /* Invalidate before waiting for the control thread's orderly shutdown. */
    atomic_store(&model.binding_invalid,1);
    atomic_store(&model.monitor_binding_reset,1);
    app_recognition_invalidate_binding();
    app_wakeword_invalidate_binding();
    pthread_mutex_lock(&model.lock);++model.binding_epoch;revoke_contacts_locked();
    model.state.bound=0;++model.state.revision;pthread_mutex_unlock(&model.lock);
}
static void observed_runtime_stopped(void) {
    app_recognition_runtime_stop(atomic_exchange(&model.binding_invalid,0));
}
typedef struct {
    DeviceActionScope scope;
    uint64_t retry_after_ms;
    int prepared, last_error;
} AiPlaybackPreparation;

/* Only the application worker performs potentially slow hardware setup.
 * The copied scope may already have been cancelled: the media API must also
 * validate its current lease before touching any hardware. */
static void prepare_ai_playback_tick(AiPlaybackPreparation *attempt,int requested,
                                     const DeviceActionScope *scope,uint64_t now) {
    if(!requested || !device_action_scope_valid(scope) || scope->pending ||
       scope->kind!=DEVICE_BUSINESS_AI || !scope->media_generation) {
        memset(attempt,0,sizeof(*attempt));return;
    }
    if(!device_action_scope_equal(&attempt->scope,scope) ||
       attempt->scope.media_generation!=scope->media_generation) {
        memset(attempt,0,sizeof(*attempt));attempt->scope=*scope;
    }
    if(attempt->prepared || now<attempt->retry_after_ms)return;
    int result=rv1106_media_prepare_playback(DEVICE_BUSINESS_AI,scope->media_generation);
    if(!result)attempt->prepared=1;
    else if(result!=-EAGAIN && result!=-EBUSY)
        attempt->retry_after_ms=now>UINT64_MAX-2000u?UINT64_MAX:now+2000u;
    if(result && result!=attempt->last_error && result!=-EAGAIN && result!=-EBUSY)
        fprintf(stderr,"AI playback preparation failed: %d\n",result);
    attempt->last_error=result;
}
static void *worker(void *unused) {
    (void)unused;
    time_t retry_after=0, expression_retry_after=0, monitor_after=0;
    int settings_error=0, expression_error=0;
    int network_interrupt_sent=0, observed_offline=0;
    uint64_t media_reconnect_deadline=0;
    AiPlaybackPreparation playback_preparation={0};
    while(!atomic_load(&model.stop)) {
        caption_playback_tick();
        mute_tick();
        room_visibility_tick();
        struct timespec now; clock_gettime(CLOCK_MONOTONIC,&now);
        if(now.tv_sec>=monitor_after){monitor_preferences_tick();monitor_after=now.tv_sec+2;}
        pthread_mutex_lock(&model.lock);
        int dirty=model.settings_dirty && now.tv_sec>=retry_after;
        int volume=model.state.volume, brightness=model.state.brightness, online=model.state.online;
        int bound=model.state.bound;
        int prepare_playback=online && bound && model.state.session==APP_UI_AI &&
            !model.state.incoming && !model.state.connected;
        DeviceActionScope playback_scope=model.state.action_scope;
        int media_active=model.state.session!=APP_UI_IDLE || model.state.incoming || model.state.connected;
        int expression_dirty=model.expression_dirty && now.tv_sec>=expression_retry_after;
        char expression_key[32]; copy(expression_key,sizeof(expression_key),model.state.expression_key);
        int expression_variant=model.state.expression_variant;
        if(dirty) model.settings_dirty=0;
        if(expression_dirty) model.expression_dirty=0;
        pthread_mutex_unlock(&model.lock);
        StreamServiceStats stream_stats;
        stream_service_get_stats(&stream_stats);
        vision_alarm_tick(stream_stats.connection_count>0);
        app_wakeword_set_context(online,bound,!media_active && !stream_stats.connection_count);
        int active_transport=media_active || stream_stats.connection_count>0;
        app_network_report_runtime(online,active_transport);
        prepare_ai_playback_tick(&playback_preparation,prepare_playback,&playback_scope,
                                model_monotonic_ms());
        AppNetworkSnapshot network;
        if(!app_network_snapshot(&network)) {
            int usable=network.has_ip && !network.connecting;
            if(network_interrupt_sent && !online) observed_offline=1;
            if(network_interrupt_sent && observed_offline && online && usable)
                network_interrupt_sent=observed_offline=0;
            /* A spontaneous Wi-Fi reassociation can temporarily hide the IP while
             * DHCP confirms its lease. Give an existing media session time to
             * recover before restarting the runtime. A manual switch stays immediate. */
            int brief_media_loss=active_transport && (!network.connecting || network.automatic_connecting);
            uint64_t tick=model_monotonic_ms();
            if(usable || !online || !brief_media_loss) media_reconnect_deadline=0;
            else if(!media_reconnect_deadline) media_reconnect_deadline=tick+6000u;
            if(!network_interrupt_sent && online && !usable &&
               (!media_reconnect_deadline || tick>=media_reconnect_deadline)) {
                network_interrupt_sent=1; observed_offline=0;
                device_reference_request_reconnect();
            }
        }
        if(volume!=model.applied_volume) {
            if(rv1106_media_set_volume(volume)==0) model.applied_volume=volume;
        }
        if(dirty) {
            int result=save_settings(volume,brightness);
            if(result) {
                pthread_mutex_lock(&model.lock); model.settings_dirty=1; pthread_mutex_unlock(&model.lock);
                retry_after=now.tv_sec+2;
                if(result!=settings_error)fprintf(stderr,"[ui] settings could not be persisted (%d)\n",result);
            }
            settings_error=result;
        }
        if(expression_dirty) {
            int result=save_expression(expression_key,expression_variant);
            if(result) {
                pthread_mutex_lock(&model.lock); model.expression_dirty=1; pthread_mutex_unlock(&model.lock);
                expression_retry_after=now.tv_sec+2;
                if(result!=expression_error)fprintf(stderr,"[ui] expression preference could not be persisted (%d)\n",result);
            }
            expression_error=result;
        }
        usleep(100000);
    }
    return NULL;
}
int app_model_start(const char *directory) {
    if(!directory) return -EINVAL;
    if(model.started) return -EALREADY;
    model.dirfd=open(directory,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
    if(model.dirfd<0) return -errno;
    pthread_mutex_lock(&model.lock);
    memset(&model.state,0,sizeof(model.state)); model.settings_dirty=model.expression_dirty=0;
    model_erase(model.mute_queue,sizeof(model.mute_queue));model.mute_head=model.mute_count=model.mute_rejected=0;
    caption_clear_pending_locked(); model.caption_serial=model.caption_dropped=0;
    memset(&model.playback_clock,0,sizeof(model.playback_clock)); model.playback_result=-EAGAIN;
    for(int i=1;i<=5;++i) model.seen[i]=atomic_load(&model.events[i]);
    model.applied_volume=-1; atomic_store(&model.stop,0);
    model.room_page_visible=0;model.room_visibility_dirty=1;model.room_entry_pending=0;++model.room_visibility_serial;
    model.state.room.total_members=-1;
    model.state.phase=APP_UI_STARTING; model.state.volume=rv1106_media_get_volume();
    if(model.state.volume<0) model.state.volume=90;
    model.state.brightness=80;
    copy(model.state.expression_key,sizeof(model.state.expression_key),"neutral");
    int fd=openat(model.dirfd,"ui-settings",O_RDONLY|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW);
    if(fd>=0) {
        char data[64]={0},extra; struct stat st;
        if(!fstat(fd,&st)&&S_ISREG(st.st_mode)&&st.st_uid==geteuid()&&!(st.st_mode&077)&&st.st_size<63) {
            ssize_t n=read(fd,data,sizeof(data)-1); int volume,brightness;
            if(n>0&&sscanf(data,"v1 %d %d %c",&volume,&brightness,&extra)==2&&volume>=0&&volume<=100&&brightness>=5&&brightness<=100) {
                model.state.volume=volume; model.state.brightness=brightness;
            }
        }
        close(fd);
    }
    fd=openat(model.dirfd,"ui-expression",O_RDONLY|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW);
    if(fd>=0) {
        char data[64]={0},key[32],extra; int variant; struct stat st;
        if(!fstat(fd,&st)&&S_ISREG(st.st_mode)&&st.st_uid==geteuid()&&!(st.st_mode&077)&&st.st_nlink==1&&st.st_size>0&&st.st_size<63) {
            ssize_t n=read(fd,data,sizeof(data)-1);
            if(n==st.st_size && sscanf(data,"v1 %31s %d %c",key,&variant,&extra)==2 && expression_key_valid(key) && variant>=0 && variant<=1) {
                copy(model.state.expression_key,sizeof(model.state.expression_key),key); model.state.expression_variant=variant;
            }
        }
        close(fd);
    }
    /* Only our fixed, private stale transaction name is removed. */
    unlinkat(model.dirfd,"ui-settings.tmp",0);
    unlinkat(model.dirfd,"ui-expression.tmp",0);
    struct stat identity;
    model.state.bound=fstatat(model.dirfd,"identity.json",&identity,AT_SYMLINK_NOFOLLOW)==0 && S_ISREG(identity.st_mode);
    pthread_mutex_unlock(&model.lock);
    load_monitor();
    DeviceObserverV1 observer={.phase=observed_phase,.binding=observed_binding,.contacts=observed_contacts,
        .ai_transcript=observed_ai_transcript,.ai_transcript_timed=observed_ai_transcript_timed,
        .ai_caption=observed_ai_caption,
        .room=observed_room,.room_snapshot=observed_room_snapshot,.session=observed_session,
        .runtime_authenticated=observed_runtime_authenticated,.runtime_stopped=observed_runtime_stopped,
        .binding_invalidated=observed_binding_invalidated,.recognition_notify=app_recognition_notify,
        .notification_overflow=app_recognition_notify_overflow,.action_scope=observed_action_scope,
        .ai_vision=observed_ai_vision};
    int rc=0;
    if(!model.observer_installed) {
        rc=device_observer_install(&observer);
        if(!rc) { app_control_observe(product_event); app_control_status_writer(write_status);
            app_control_local_handler(local_control);model.observer_installed=1; }
    }
    if(!rc) { int error=pthread_create(&model.thread,NULL,worker,NULL); if(error)rc=-error; }
    if(rc) {close(model.dirfd);model.dirfd=-1;return rc;}
    model.started=1; return 0;
}
void app_model_stop(void) {
    if(!model.started) return;
    atomic_store(&model.stop,1); pthread_join(model.thread,NULL);
    app_model_vision_enable(0);
    monitor_preferences_tick();
    pthread_mutex_lock(&model.lock);
    caption_reset_locked();
    int dirty=model.settings_dirty,volume=model.state.volume,brightness=model.state.brightness;
    int expression_dirty=model.expression_dirty,expression_variant=model.state.expression_variant;
    char expression_key[32]; copy(expression_key,sizeof(expression_key),model.state.expression_key);
    pthread_mutex_unlock(&model.lock);
    if(dirty && save_settings(volume,brightness)) fprintf(stderr,"[ui] final settings save failed\n");
    if(expression_dirty && save_expression(expression_key,expression_variant)) fprintf(stderr,"[ui] final expression save failed\n");
    pthread_mutex_lock(&model.monitor_lock);
    close(model.dirfd);model.dirfd=-1;model.started=0;
    pthread_mutex_unlock(&model.monitor_lock);
}
