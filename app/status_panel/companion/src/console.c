// SPDX-License-Identifier: MIT
/* Text interaction uses exactly the same snapshots and actions as touch.
 * It has no separate call context and never sees a device credential. */
#include "companion_console.h"
#include "xiaotai/ui_contract.h"
#include "xiaotai/ui_details.h"
#include "xiaotai/json.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>

typedef xiaotai_json_writer_t Writer;
#define NUM(key,n) xiaotai_json_put_int(w,key,(int64_t)(n))
#define BOOL(key,n) xiaotai_json_put_bool(w,key,!!(n))
#define STR(key,s) xiaotai_json_put_string(w,key,s)
static int post_value(AppUiAction action,int value)
{
    return xiaotai_ui_companion_post(&(AppUiRequest){.action=action,.value=value});
}
static void wake_status(Writer *w)
{
    AppWakewordSnapshot v;
    xiaotai_ui_companion_read(&(AppUiRead){.wake=&v});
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
}
static void sound_status(Writer *w)
{
    AppRecognitionSnapshot v;
    if (xiaotai_ui_companion_read(&(AppUiRead){.recognition=&v})) return;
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
            const AppRecognitionResult *r=&t->results[i];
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
}
static void status(Writer *w,const AppUiSnapshot *s,long pid)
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
    NUM("media_generation",s->media_generation);
    BOOL("microphone_muted",s->microphone_muted);
    BOOL("camera_muted",s->camera_muted);
    BOOL("ai_vision_enabled",s->ai_vision_enabled);
    NUM("volume",s->live.volume_percent);
    NUM("brightness",s->settings.brightness_percent);
    STR("expression_key",s->expression_key);
    NUM("ai_session_epoch",s->ai_session_epoch);
    /* Existing diagnostic clients use user=1 and assistant=2. */
    NUM("ai_caption_speaker",s->live.ai_speaker==XIAOTAI_UI_SPEAKER_USER?1:
        s->live.ai_speaker==XIAOTAI_UI_SPEAKER_ASSISTANT?2:0);
    NUM("ai_caption_bytes",strlen(s->ai_text));
    STR("status",s->status);
    STR("error",s->error);
    xiaotai_json_array_begin(w,"ringing");
    for (unsigned i=0;i<s->incoming_count;++i) {
        const AppRinging *r=&s->ringing[i];
        xiaotai_json_object_begin(w,NULL);
        NUM("ticket",r->scope.ticket_generation);
        STR("name",r->peer);
        BOOL("wechat",r->wechat);
        BOOL("video",r->video);
        xiaotai_json_object_end(w);
    }
    xiaotai_json_array_end(w);
    const AppUiRoomSnapshot *room=&s->room;
    xiaotai_json_object_begin(w,"room");
    BOOL("known",room->known);
    BOOL("assigned",room->assigned);
    STR("code",room->code);
    NUM("action_generation",room->action_generation);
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
        const AppUiRoomMember *item=&room->members[i];
        xiaotai_json_object_begin(w,NULL);
        STR("name",item->name);
        NUM("online",item->online);
        BOOL("speaking",item->speaking);
        BOOL("is_self",item->is_self);
        xiaotai_json_object_end(w);
    }
    xiaotai_json_array_end(w);
    xiaotai_json_object_end(w);
    AppNetworkSnapshot net={0};
    if (!xiaotai_ui_companion_read(&(AppUiRead){.network=&net})) {
        BOOL("network_ready",net.has_ip);
        STR("ipv4",net.ipv4);
        BOOL("connecting",net.connecting);
    }
    VisionMonitorSnapshot eye;
    xiaotai_ui_companion_read(&(AppUiRead){.vision=&eye});
    xiaotai_json_object_begin(w,"vision");
    BOOL("enabled",eye.enabled);
    NUM("state",eye.state);
    NUM("frames",eye.frames);
    BOOL("flame_available",eye.flame_available);
    BOOL("fall_available",eye.fall_available);
    BOOL("flame_confirmed",eye.flame_confirmed);
    BOOL("fall_confirmed",eye.fall_confirmed);
    NUM("error",eye.error);
    xiaotai_json_object_end(w);
    wake_status(w);
}
static int decimal(const char *s,uint32_t *out)
{
    if (!s || !*s) return -EINVAL;
    uint32_t n=0;
    for (;*s;++s) {
        if (*s<'0' || *s>'9') return -EINVAL;
        unsigned digit=(unsigned)(*s-'0');
        if (n>(UINT32_MAX-digit)/10) return -ERANGE;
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
static int decision(const char *line,const AppUiSnapshot *s,AppUiRequest *q)
{
    bool accept=!strncmp(line,"accept",6);
    const char *arg=line+6;
    uint32_t ticket=0;
    if (*arg && (*arg!=' ' || decimal(arg+1,&ticket) || !ticket)) return -EINVAL;
    if (!*arg && s->incoming_count!=1) return -ESTALE;
    for (unsigned i=0;i<s->incoming_count;++i) if (!ticket || s->ringing[i].scope.ticket_generation==ticket) {
        if (!i) return post(accept?XIAOTAI_UI_ANSWER:XIAOTAI_UI_REJECT,s->ringing[i].scope.ticket_generation,0);
        q->action=accept?APP_UI_ACT_ACCEPT:APP_UI_ACT_REJECT;
        q->action_scope=s->ringing[i].scope;
        return xiaotai_ui_companion_post(q);
    }
    return -ESTALE;
}
static int dial(const char *line,const AppUiSnapshot *s)
{
    char cmd[10],arg[16],type[12],extra[2];
    uint32_t index;
    if (sscanf(line,"%9s %15s %11s %1s",cmd,arg,type,extra)!=3 ||
        (strcmp(cmd,"call") && strcmp(cmd,"wxcall")) || decimal(arg,&index) ||
        (strcmp(type,"audio") && strcmp(type,"video"))) return -EINVAL;
    bool wx=!strcmp(cmd,"wxcall");
    for (int i=0;i<s->contact_count;++i) {
        const AppUiContact *p=&s->contacts[i];
        if (p->wechat!=wx || (uint32_t)p->index!=index) continue;
        if (!wx) return post(!strcmp(type,"video")?XIAOTAI_UI_VIDEO_DIAL:XIAOTAI_UI_DIAL,
                             s->live.contacts_generation,(uint16_t)index);
        return post(!strcmp(type,"video")?XIAOTAI_UI_WECHAT_VIDEO_DIAL:XIAOTAI_UI_WECHAT_AUDIO_DIAL,
                    s->live.contacts_generation,(uint16_t)index);
    }
    return -ENOENT;
}
static int perform(const char *line,const AppUiSnapshot *s,Writer *w)
{
    AppUiRequest q={.action_scope=s->action_scope,.media_generation=s->media_generation,
        .room_generation=s->room.action_generation};
    memcpy(q.expected_room_code,s->room.code,sizeof(q.expected_room_code));
    if (!strcmp(line,"exit")) return post_value(APP_UI_ACT_EXIT,0);
    if (!strcmp(line,"wakeword status")) { wake_status(w); return 0; }
    if (!strcmp(line,"recognition status")) { sound_status(w); return 0; }
    if (!strncmp(line,"bind-confirm ",13) || !strncmp(line,"bind-decline ",13)) {
        uint32_t ticket=0;
        if (decimal(line+13,&ticket) || !ticket) return -EINVAL;
        if (s->phase!=APP_UI_BINDING || ticket!=s->binding_ticket) return -ESTALE;
        return post(line[5]=='c'?XIAOTAI_UI_BIND_CONFIRM:XIAOTAI_UI_BIND_CANCEL,s->live.binding.generation,0);
    }
    if (!strcmp(line,"binding")) {
        if (s->phase!=APP_UI_BINDING || (!s->live.binding.code[0] && !s->binding_ticket)) return -ENOENT;
        if (!s->binding_ticket) {
            STR("binding_code",s->live.binding.code);
            NUM("expires",s->binding_expires);
        }
        NUM("ticket",s->binding_ticket);
        return 0;
    }
    if (!strcmp(line,"contacts") || !strcmp(line,"wxcontacts")) {
        bool wx=*line=='w';
        xiaotai_json_array_begin(w,"contacts");
        for (int i=0;i<s->contact_count;++i) {
            const AppUiContact *p=&s->contacts[i];
            if (p->wechat!=wx) continue;
            xiaotai_json_object_begin(w,NULL);
            NUM("index",p->index);
            STR("name",p->name);
            BOOL("online",p->online);
            xiaotai_json_object_end(w);
        }
        xiaotai_json_array_end(w);
        return s->live.online?post(XIAOTAI_UI_CONTACTS_REFRESH,0,0):-ENETDOWN;
    }
    if (!strncmp(line,"wakeword ",9)) {
        const char *value=line+9;
        int level=!strcmp(value,"off")?0:!strcmp(value,"high")?1:
            (!strcmp(value,"on") || !strcmp(value,"medium"))?2:!strcmp(value,"low")?3:-1;
        return post_value(APP_UI_ACT_WAKEWORD,level);
    }
    if (!strncmp(line,"recognition ",12)) {
        const char *value=line+12;
        if (!strcmp(value,"on") || !strcmp(value,"off")) return post_value(APP_UI_ACT_SOUND,!strcmp(value,"on"));
        if (!strcmp(value,"speech on") || !strcmp(value,"speech off"))
            return post_value(APP_UI_ACT_SPEECH,!strcmp(value,"speech on"));
        if (!strcmp(value,"refresh")) q.action=APP_UI_ACT_RECOGNITION_REFRESH;
        else if (!strcmp(value,"replay")) return post_value(APP_UI_ACT_REPLAY,1);
        else if (!strcmp(value,"stop")) q.action=APP_UI_ACT_STOP_SPEECH;
        else if (!strncmp(value,"cooldown ",9)) {
            uint32_t seconds;
            return decimal(value+9,&seconds)?-EINVAL:post_value(APP_UI_ACT_COOLDOWN,seconds);
        } else return -EINVAL;
        return xiaotai_ui_companion_post(&q);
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
    if (!strcmp(line,"reconnect")) { q.action=APP_UI_ACT_RECONNECT; return xiaotai_ui_companion_post(&q); }
    if (!strcmp(line,"room ptt up")) { q.action=APP_UI_ACT_PTT_STOP;return xiaotai_ui_companion_post(&q); }
    if (!strcmp(line,"room view on") || !strcmp(line,"room view off")) {
        post_value(APP_UI_ACT_ROOM_PAGE,!strcmp(line,"room view on"));
        return 0;
    }
    if (!strncmp(line,"accept",6) || !strncmp(line,"reject",6)) return decision(line,s,&q);
    if (!strcmp(line,"hangup") || !strcmp(line,"cancel")) {
        if (s->incoming || s->session==APP_UI_IDLE) return -ESTALE;
        q.action=APP_UI_ACT_HANGUP;
        return xiaotai_ui_companion_post(&q);
    }
    if (!s->live.online) return -ENETDOWN;
    if (!strncmp(line,"call ",5) || !strncmp(line,"wxcall ",7)) return dial(line,s);
    if (!strcmp(line,"ai")) return post(XIAOTAI_UI_AI_START,0,0);
    else if (!strcmp(line,"interrupt") && s->session==APP_UI_AI) q.action=APP_UI_ACT_AI_INTERRUPT;
    else if ((!strcmp(line,"ai vision on") || !strcmp(line,"ai vision off")) && s->session==APP_UI_AI) {
        q.action=APP_UI_ACT_AI_VISION;
        q.value=!strcmp(line,"ai vision on");
    } else if (!strcmp(line,"camera on") || !strcmp(line,"camera off") ||
               !strcmp(line,"microphone on") || !strcmp(line,"microphone off")) {
        if (!s->connected || (s->session!=APP_UI_CALL && s->session!=APP_UI_WECHAT &&
            s->session!=APP_UI_STREAM)) return -ESTALE;
        q.action=*line=='c'?APP_UI_ACT_CAMERA_MUTE:APP_UI_ACT_MICROPHONE_MUTE;
        q.value=strstr(line," off")!=NULL;
    } else if (!strcmp(line,"room leave")) q.action=APP_UI_ACT_ROOM_LEAVE;
    else if (!strcmp(line,"room ptt down") && s->room.connected) q.action=APP_UI_ACT_PTT_START;
    else if (!strcmp(line,"room refresh")) q.action=APP_UI_ACT_ROOM_REFRESH;
    else return -EINVAL;
    return xiaotai_ui_companion_post(&q);
}
int xt_console_request(const char *command,long pid,char *reply,size_t size)
{
    if (!command || !reply || !size) return -EINVAL;
    AppUiSnapshot snapshot;
    xiaotai_ui_companion_read(&(AppUiRead){.state=&snapshot});
    Writer writer;
    xiaotai_json_writer_init(&writer,reply,size);
    xiaotai_json_object_begin(&writer,NULL);
    if (!strcmp(command,"status")) status(&writer,&snapshot,pid);
    else {
        int rc=perform(command,&snapshot,&writer);
        xiaotai_json_put_bool(&writer,"accepted",!rc);
        if (rc) xiaotai_json_put_int(&writer,"error_code",rc);
    }
    xiaotai_json_object_end(&writer);
    size_t length=0;
    return xiaotai_json_writer_end(&writer,&length)?-ENOSPC:(int)length;
}
