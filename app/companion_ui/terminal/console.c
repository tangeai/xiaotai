// SPDX-License-Identifier: MIT
/* Text interaction uses exactly the same snapshots and actions as touch.
 * It has no separate call context and never sees a device credential. */
#include "companion_console.h"
#include "xiaotai/ui_contract.h"
#include "panel_state.h"
#include "directory.h"
#include "xiaotai/json.h"
#include "render_context.h"
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

typedef xiaotai_json_writer_t Writer;
#define NUM(key,n) xiaotai_json_put_int(w,key,(int64_t)(n))
#define BOOL(key,n) xiaotai_json_put_bool(w,key,!!(n))
#define STR(key,s) xiaotai_json_put_string(w,key,s)
/* Echo exactly the generation the caller saw, even in clients using
 * IEEE-754 JSON numbers. A ticket is an opaque decimal string. */
static void token(Writer *w, const char *key, uint64_t value)
{
    char buf[21];
    snprintf(buf, sizeof buf, "%" PRIu64, value);
    STR(key, buf);
}

#if XIAOTAI_FEATURE_AI_TALK
static int wake_status(Writer *w)
{
    AppWakewordSnapshot v={0};
    int rc=panel_companion_read(&(AppUiRead){.wake=&v});
    if (rc) return rc;
    if (v.error==-EAGAIN) return -EAGAIN;
    xiaotai_json_object_begin(w,"wakeword");
    BOOL("requested",v.requested);
    BOOL("ready",v.ready);
    BOOL("subscribed",v.subscribed);
    NUM("sensitivity",v.sensitivity);
    NUM("state",v.state);
    NUM("error",v.error);
    NUM("triggered",v.triggered);
    NUM("rejected",v.rejected);
    NUM("gaps",v.gaps);
    NUM("valid_samples",v.valid_samples);
    NUM("inferences",v.inferences);
    NUM("inference_total_us",v.inference_total_us);
    NUM("inference_max_us",v.inference_max_us);
    NUM("score_milli",v.score*1000);
    NUM("max_score_milli",v.max_score*1000);
    NUM("threshold_milli",v.threshold*1000);
    NUM("arena_used",v.arena_used);
    NUM("arena_capacity",v.arena_capacity);
    NUM("pcm_peak",v.pcm_peak);
    xiaotai_json_object_end(w);
    return 0;
}
#endif
static int sound_status(Writer *w)
{
    AppRecognitionSnapshot v;
    int rc=panel_companion_read(&(AppUiRead){.recognition=&v});
    if (rc) return rc;
    xiaotai_json_object_begin(w,"recognition");
    BOOL("requested_enabled",v.requested_enabled);
    BOOL("enabled",v.enabled);
    BOOL("configured",v.configured);
    BOOL("effective_enabled",v.effective_enabled);
    BOOL("aed_ready",v.aed_ready);
    NUM("state",v.state);
    NUM("revision",v.revision);
    NUM("config_revision",v.config_revision);
    NUM("pending_segments",v.pending_segments);
    NUM("gaps",v.gaps);
    NUM("active_tasks",v.active_tasks);
    NUM("cooldown_seconds",v.cooldown_seconds);
    NUM("cooldown_remaining_ms",v.cooldown_remaining_ms);
    NUM("remaining",v.remaining);
    BOOL("speech_enabled",v.speech_enabled);
    BOOL("speech_playing",v.speech_playing);
    STR("error",v.error);
    STR("status",v.status);
    if (v.has_current_task) {
        const AppRecognitionTask *t=&v.current_task;
        xiaotai_json_object_begin(w,"current_task");
        STR("request_id",t->request_id);
        STR("status",t->status);
        NUM("status_revision",t->status_revision);
        NUM("upload_bytes",t->upload_bytes);
        NUM("upload_total",t->upload_total);
        BOOL("terminal",t->terminal);
        STR("error",t->error);
        xiaotai_json_array_begin(w,"results");
        for (unsigned i=0;i<t->result_count;++i) {
            AppRecognitionResult item;
            if (panel_recognition_result(v.results_revision,i,&item)) break;
            const AppRecognitionResult *r=&item;
            xiaotai_json_object_begin(w,NULL);
            STR("scheme_name",r->scheme_name);
            STR("item_id",r->item_id);
            STR("status",r->status);
            BOOL("alarm",r->alarm);
            STR("summary",r->summary);
            STR("speech_status",r->speech_status);
            xiaotai_json_object_end(w);
        }
        xiaotai_json_array_end(w);
        xiaotai_json_object_end(w);
    }
    xiaotai_json_object_end(w);
    return 0;
}
static void status(Writer *w,const AppUiSnapshot *s,int32_t pid)
{
    NUM("pid",pid);
    BOOL("process_running",1);
    BOOL("commands_ready",s->phase!=APP_UI_STARTING);
    NUM("ui_phase",s->phase);
    BOOL("online",s->live.online);
    BOOL("bound",s->bound);
    NUM("session",s->session);
    BOOL("incoming",s->incoming);
    BOOL("connected",s->connected);
    token(w,"generation",s->action_scope.generation);
#if COMPANION_PHONE
    token(w,"contacts_generation",s->live.contacts_generation);
#endif
    token(w,"media_generation",s->media_generation);
    BOOL("microphone_muted",s->microphone_muted);
#if XIAOTAI_FEATURE_VIDEO_CALL
    BOOL("camera_muted",s->camera_muted);
#endif
#if XIAOTAI_FEATURE_AI_TALK
    BOOL("ai_vision_enabled",s->ai_vision_enabled);
#endif
    NUM("volume",s->live.volume_percent);
    NUM("brightness",s->settings.brightness_percent);
    STR("expression_key",s->expression_key);
#if XIAOTAI_FEATURE_AI_TALK
    token(w,"ai_session_epoch",s->ai_session_epoch);
    /* Existing diagnostic clients use user=1 and assistant=2. */
    NUM("ai_caption_speaker",s->live.ai_speaker==XIAOTAI_UI_SPEAKER_USER?1:
        s->live.ai_speaker==XIAOTAI_UI_SPEAKER_ASSISTANT?2:0);
    NUM("ai_caption_bytes",strlen(s->ai_text));
#endif
    STR("status",s->status);
    STR("error",s->error);
#if COMPANION_PHONE
    xiaotai_json_array_begin(w,"ringing");
    for (unsigned i=0;i<s->incoming_count;++i) {
        const AppRinging *r=&s->ringing[i];
        xiaotai_json_object_begin(w,NULL);
        token(w,"ticket",r->scope.ticket_generation);
        STR("name",r->peer);
        BOOL("wechat",r->wechat);
        BOOL("video",r->video);
        xiaotai_json_object_end(w);
    }
    xiaotai_json_array_end(w);
#endif
#if XIAOTAI_FEATURE_ROOM
    const AppUiRoomSnapshot *room=&s->room;
    xiaotai_json_object_begin(w,"room");
    BOOL("known",room->known);
    BOOL("assigned",room->assigned);
    STR("code",room->code);
    token(w,"action_generation",room->action_generation);
    NUM("phase",room->phase);
    BOOL("foreground",room->foreground);
    BOOL("connected",room->connected);
    BOOL("talking",room->talking);
    BOOL("pending",room->pending);
    NUM("error_code",room->error_code);
    STR("status",room->status);
    STR("error",room->error);
    NUM("total_members",room->total_members);
    BOOL("members_truncated",room->members_truncated);
    xiaotai_json_array_begin(w,"members");
    for (int i=0;i<room->member_count;++i) {
        AppUiRoomMember row;
        if (read_member(s->live.revision,(unsigned)i,&row)) break;
        const AppUiRoomMember *item=&row;
        xiaotai_json_object_begin(w,NULL);
        STR("name",item->name);
        NUM("online",item->online);
        BOOL("speaking",item->speaking);
        BOOL("is_self",item->is_self);
        xiaotai_json_object_end(w);
    }
    xiaotai_json_array_end(w);
    xiaotai_json_object_end(w);
#endif
    AppNetworkSnapshot net={0};
    if (!panel_companion_read(&(AppUiRead){.network=&net})) {
        BOOL("network_ready",net.has_ip);
        STR("ipv4",net.ipv4);
        BOOL("connecting",net.connecting);
    }
    VisionMonitorSnapshot eye={0};
    int vision_rc=panel_companion_read(&(AppUiRead){.vision=&eye});
    xiaotai_json_object_begin(w,"vision");
    BOOL("available",!vision_rc);
    if (vision_rc) {
        NUM("error",vision_rc);
        xiaotai_json_object_end(w);
        return;
    }
    BOOL("enabled",eye.enabled);
    NUM("state",eye.state);
    BOOL("flame_available",eye.flame_available);
    BOOL("fall_available",eye.fall_available);
    BOOL("flame_confirmed",eye.flame_confirmed);
    BOOL("fall_confirmed",eye.fall_confirmed);
    NUM("error",eye.error);
    xiaotai_json_object_end(w);
#if XIAOTAI_FEATURE_AI_TALK
    wake_status(w);
#endif
}
static int decimal64(const char *s,uint64_t *out)
{
    if (!s || !*s) return -EINVAL;
    uint64_t n=0;
    for (;*s;++s) {
        if (*s<'0' || *s>'9') return -EINVAL;
        unsigned digit=(unsigned)(*s-'0');
        if (n>(UINT64_MAX-digit)/10) return -ERANGE;
        n=n*10+digit;
    }
    *out=n;
    return 0;
}
/* Only the credential-checked private local control socket reaches this
 * adapter. Open input channels must call xiaotai_ui_post_external. */
static int post(unsigned action,uint64_t generation,uint16_t value)
{
    xiaotai_ui_request_t q={.version=XIAOTAI_UI_CONTRACT_VERSION,.size=sizeof(q),
        .action=action,.generation=generation,.value=value};
    int rc=xiaotai_ui_post(&q);
    if (rc==XIAOTAI_ERR_BUSY) return -EAGAIN;
    if (rc==XIAOTAI_ERR_INVALID_STATE) return -ESTALE;
    return rc?-EINVAL:0;
}
static int decimal(const char *s,uint32_t *out)
{
    uint64_t value;
    int rc=decimal64(s,&value);
    if (rc) return rc;
    if (value>UINT32_MAX) return -ERANGE;
    *out=(uint32_t)value;
    return 0;
}

static bool command(const char *line,const char *prefix)
{
    size_t n=strlen(prefix);
    return !strncmp(line,prefix,n) && (!line[n] || line[n]==' ');
}

static int require_token(const char *arg,uint64_t expected)
{
    if (!*arg || !expected) return -ESTALE;
    uint64_t value;
    if (*arg!=' ' || decimal64(arg+1,&value)) return -EINVAL;
    return value==expected ? 0 : -ESTALE;
}

#if COMPANION_PHONE
static int decision(const char *line,const AppUiSnapshot *s)
{
    bool accept=!strncmp(line,"accept",6);
    const char *arg=line+6;
    uint64_t ticket;
    if (!*arg) return -ESTALE;
    if (*arg!=' ' || decimal64(arg+1,&ticket)) return -EINVAL;
    if (!ticket) return -ESTALE;
    for (unsigned i=0;i<s->incoming_count;++i) if (s->ringing[i].scope.ticket_generation==ticket) {
        if (!i) return post(accept?XIAOTAI_UI_ANSWER:XIAOTAI_UI_REJECT,s->ringing[i].scope.ticket_generation,0);
        return panel_decide_other_ring(&s->ringing[i].scope,accept);
    }
    return -ESTALE;
}
static int dial(const char *line,const AppUiSnapshot *s)
{
    char cmd[10],arg[16],type[12],book[21],extra[2];
    uint32_t index;
    uint64_t generation;
    int fields=sscanf(line,"%9s %15s %11s %20s %1s",cmd,arg,type,book,extra);
    if (fields==3) return -ESTALE;
    if (fields!=4 || (strcmp(cmd,"call") && strcmp(cmd,"wxcall")) ||
        decimal(arg,&index) || index>UINT16_MAX || decimal64(book,&generation) ||
        (strcmp(type,"audio") && strcmp(type,"video"))) return -EINVAL;
    if (!generation || generation!=s->live.contacts_generation) return -ESTALE;
    if (!s->live.online) return -ENETDOWN;
    bool wx=!strcmp(cmd,"wxcall");
    if (!companion_call_enabled(wx,!strcmp(type,"video"))) return -ENOTSUP;
    for (int i=0;i<s->contact_count;++i) {
        AppUiContact row;
        if (read_contact(s,(unsigned)i,&row)) return -EAGAIN;
        const AppUiContact *p=&row;
        if (p->wechat!=wx || (uint32_t)p->index!=index) continue;
        /* Legacy device video commands follow the shared audio-only call policy. */
        if (!wx) return post(XIAOTAI_FEATURE_CALL ? XIAOTAI_UI_DIAL : XIAOTAI_UI_VIDEO_DIAL,
                             s->live.contacts_generation,(uint16_t)index);
        return post(!strcmp(type,"video")?XIAOTAI_UI_WECHAT_VIDEO_DIAL:XIAOTAI_UI_WECHAT_AUDIO_DIAL,
                    s->live.contacts_generation,(uint16_t)index);
    }
    return -ENOENT;
}
#endif
static int end_session(const char *line,const AppUiSnapshot *s)
{
    int rc=require_token(line+6,s->action_scope.generation);
    if (rc) return rc;
    if (s->incoming || s->session==APP_UI_IDLE) return -ESTALE;
#if COMPANION_PHONE
    if (s->session==APP_UI_CALL || s->session==APP_UI_WECHAT)
        return post(XIAOTAI_UI_HANGUP,s->action_scope.generation,0);
#endif
#if XIAOTAI_FEATURE_AI_TALK
    if (s->session==APP_UI_AI) return post(XIAOTAI_UI_AI_STOP,s->action_scope.generation,0);
#endif
#if XIAOTAI_FEATURE_LIVE_VIEW
    if (s->session==APP_UI_STREAM) return post(XIAOTAI_UI_VIEW_CLOSE,s->action_scope.generation,0);
#endif
#if XIAOTAI_FEATURE_ROOM
    if (s->session==APP_UI_ROOM) return post(XIAOTAI_UI_ROOM_DISCONNECT,s->action_scope.generation,0);
#endif
    return -ENOTSUP;
}

static int perform(const char *line,const AppUiSnapshot *s,Writer *w)
{
    if (!strcmp(line,"exit")) { panel_request_exit(); return 0; }
#if XIAOTAI_FEATURE_AI_TALK
    if (!strcmp(line,"wakeword status")) return wake_status(w);
#endif
    if (!strcmp(line,"recognition status")) return sound_status(w);
    if (command(line,"bind-confirm") || command(line,"bind-decline")) {
        if (s->phase!=APP_UI_BINDING) return -ESTALE;
        int rc=require_token(line+12,s->binding_ticket);
        if (rc) return rc;
        return post(line[5]=='c'?XIAOTAI_UI_BIND_CONFIRM:XIAOTAI_UI_BIND_CANCEL,s->live.binding.generation,0);
    }
    if (!strcmp(line,"binding")) {
        if (s->phase!=APP_UI_BINDING || (!s->live.binding.code[0] && !s->binding_ticket)) return -ENOENT;
        if (!s->binding_ticket) {
            STR("binding_code",s->live.binding.code);
            NUM("expires",s->binding_expires);
        }
        token(w,"ticket",s->binding_ticket);
        return 0;
    }
#if COMPANION_PHONE
    if ((COMPANION_DEVICE_CALL && !strcmp(line,"contacts")) || (XIAOTAI_FEATURE_WECHAT && !strcmp(line,"wxcontacts"))) {
        bool wx=*line=='w';
        token(w,"contacts_generation",s->live.contacts_generation);
        xiaotai_json_array_begin(w,"contacts");
        for (int i=0;i<s->contact_count;++i) {
            AppUiContact row;
            if (read_contact(s,(unsigned)i,&row)) {
                xiaotai_json_array_end(w);
                return -EAGAIN;
            }
            const AppUiContact *p=&row;
            if (p->wechat!=wx) continue;
            xiaotai_json_object_begin(w,NULL);
            NUM("index",p->index);
            STR("name",p->name);
            BOOL("online",p->presence==COMP_PRESENCE_ONLINE);
            xiaotai_json_object_end(w);
        }
        xiaotai_json_array_end(w);
        return 0;
    }
    if ((COMPANION_DEVICE_CALL && !strcmp(line,"contacts refresh")) ||
        (XIAOTAI_FEATURE_WECHAT && !strcmp(line,"wxcontacts refresh")))
        return s->live.online?post(XIAOTAI_UI_CONTACTS_REFRESH,0,0):-ENETDOWN;
#endif
#if XIAOTAI_FEATURE_AI_TALK
    if (!strncmp(line,"wakeword ",9)) {
        const char *value=line+9;
        int level=!strcmp(value,"off")?0:!strcmp(value,"high")?1:
            (!strcmp(value,"on") || !strcmp(value,"medium"))?2:!strcmp(value,"low")?3:-1;
        return panel_monitor(UI_MONITOR_WAKEWORD,level);
    }
#endif
    if (!strncmp(line,"recognition ",12)) {
        const char *value=line+12;
        if (!strcmp(value,"on") || !strcmp(value,"off")) return panel_monitor(UI_MONITOR_SOUND,!strcmp(value,"on"));
        if (!strcmp(value,"speech on") || !strcmp(value,"speech off"))
            return panel_monitor(UI_MONITOR_SPEECH,!strcmp(value,"speech on"));
        if (!strcmp(value,"refresh")) return panel_monitor(UI_MONITOR_RECOGNITION_REFRESH,0);
        else if (!strcmp(value,"replay")) return panel_monitor(UI_MONITOR_REPLAY,0);
        else if (!strcmp(value,"stop")) return panel_monitor(UI_MONITOR_STOP_SPEECH,0);
        else if (!strncmp(value,"cooldown ",9)) {
            uint32_t seconds;
            return decimal(value+9,&seconds)?-EINVAL:panel_monitor(UI_MONITOR_COOLDOWN,seconds);
        } else return -EINVAL;
    }
    if (!strncmp(line,"volume ",7) || !strncmp(line,"brightness ",11)) {
        uint32_t value;
        bool light=*line=='b';
        if (decimal(line+(light?11:7),&value) || value>100 || (light && value<5)) return -EINVAL;
        if (!light) return post(XIAOTAI_UI_SET_OUTPUT,0,(uint16_t)value);
        xiaotai_ui_request_t brightness={.version=XIAOTAI_UI_CONTRACT_VERSION,.size=sizeof(brightness),
            .action=XIAOTAI_UI_SETTING_SET,.muted=XIAOTAI_UI_SETTING_BRIGHTNESS,.value=(uint16_t)value};
        int rc=xiaotai_ui_post(&brightness);
        return !rc?0:rc==XIAOTAI_ERR_BUSY?-EAGAIN:-EINVAL;
    }
    if (!strcmp(line,"reconnect")) return panel_reconnect();
#if COMPANION_PHONE
    if (command(line,"accept") || command(line,"reject")) return decision(line,s);
#endif
    if (command(line,"hangup") || command(line,"cancel")) return end_session(line,s);
#if COMPANION_PHONE
    if ((COMPANION_DEVICE_CALL && command(line,"call")) || (XIAOTAI_FEATURE_WECHAT && command(line,"wxcall"))) return dial(line,s);
#endif
#if XIAOTAI_FEATURE_ROOM
    if (command(line,"room ptt up") || command(line,"room ptt down") ||
        command(line,"room leave") || command(line,"room view off")) {
        const char *prefix=command(line,"room ptt up")?"room ptt up":
                           command(line,"room ptt down")?"room ptt down":
                           command(line,"room leave")?"room leave":"room view off";
        int rc=require_token(line+strlen(prefix),s->room.action_generation);
        if (rc) return rc;
        if (command(line,"room leave"))
            return panel_change_assignment(s->room.action_generation,s->room.code,NULL);
        if (!s->live.room.state) return -ESTALE;
        return post(command(line,"room ptt up") ? XIAOTAI_UI_ROOM_LISTEN :
                    command(line,"room ptt down") ? XIAOTAI_UI_ROOM_TALK : XIAOTAI_UI_ROOM_DISCONNECT,
                    s->room.action_generation,0);
    }
    if (!strcmp(line,"room view on")) return panel_room_page(true);
#endif
    if (!s->live.online) return -ENETDOWN;
#if XIAOTAI_FEATURE_AI_TALK
    if (!strcmp(line,"ai")) return post(XIAOTAI_UI_AI_START,0,0);
    if (command(line,"interrupt")) {
        int rc=require_token(line+9,s->action_scope.generation);
        return rc ? rc : panel_interrupt(&s->action_scope);
    }
#endif
#if COMPANION_PHONE || XIAOTAI_FEATURE_AI_TALK
    static const char *const switches[6] = {
#if XIAOTAI_FEATURE_VIDEO_CALL
        [0]="camera on", [1]="camera off",
#endif
#if COMPANION_PHONE
        [2]="microphone on", [3]="microphone off",
#endif
#if XIAOTAI_FEATURE_AI_TALK
        [4]="ai vision on", [5]="ai vision off",
#endif
    };
    for (size_t i=0;i<sizeof switches/sizeof *switches;++i) {
        if (!switches[i] || !command(line,switches[i])) continue;
        int rc=require_token(line+strlen(switches[i]),s->action_scope.generation);
        if (rc) return rc;
#if XIAOTAI_FEATURE_AI_TALK
        if (i>=4) return panel_ai_camera(&s->action_scope,i==4);
#endif
#if COMPANION_PHONE
        if (!s->connected || (s->session!=APP_UI_CALL && s->session!=APP_UI_WECHAT)) return -ESTALE;
        return panel_set_privacy(&s->action_scope,s->media_generation,i<2,(i&1)!=0);
#endif
    }
#endif
#if XIAOTAI_FEATURE_ROOM
    if (!strcmp(line,"room refresh")) return post(XIAOTAI_UI_ROOM_SYNC,0,0);
#endif
    return -EINVAL;
}
int xt_console_request(const char *command,int32_t pid,char *reply,size_t size)
{
    if (!command || !reply || !size) return -EINVAL;
    /* A driver callback can briefly own the snapshot lock. Only re-read
     * before admission or for idempotent settings and read-only queries.
     * Never replay a dial, answer, toggle or other side effect. */
    AppUiSnapshot snapshot;
    const bool retryable=!strncmp(command,"wakeword ",9) || !strcmp(command,"recognition status") ||
                         !strcmp(command,"recognition on") || !strcmp(command,"recognition off") ||
                         !strncmp(command,"recognition speech ",19) || !strncmp(command,"brightness ",11) ||
                         !strncmp(command,"volume ",7);
    Writer writer;
    for (unsigned attempt=0;;++attempt) {
        int rc=panel_companion_read(&(AppUiRead){.state=&snapshot});
        bool retry=rc==-EAGAIN || rc==-ESTALE;
        xiaotai_json_writer_init(&writer,reply,size);
        xiaotai_json_object_begin(&writer,NULL);
        if (!rc) {
            if (!strcmp(command,"status")) {
                status(&writer,&snapshot,pid);
                break;
            }
            rc=perform(command,&snapshot,&writer);
            retry=retryable && rc==-EAGAIN;
        }
        if (retry && attempt<8) {
            ui_platform_pause(2);
            continue;
        }
        xiaotai_json_put_bool(&writer,"accepted",!rc);
        if (rc) xiaotai_json_put_int(&writer,"error_code",rc);
        break;
    }
    xiaotai_json_object_end(&writer);
    size_t length=0;
    return xiaotai_json_writer_end(&writer,&length)?-ENOSPC:(int)length;
}
