// SPDX-License-Identifier: MIT
#include "xiaotai/terminal_wire.h"
#include "access_store.h"
#include "fields.h"
#include <stdio.h>
#include <stdlib.h>

static bool audio(cJSON *p,const char *key,bool opus)
{
    cJSON *d=cJSON_AddObjectToObject(p,key);
    return d && cJSON_AddStringToObject(d,"codec",opus?"opus":"g711a") &&
           cJSON_AddNumberToObject(d,"sample_rate",opus?16000:8000) && cJSON_AddNumberToObject(d,"channels",1);
}
static bool matches(const cJSON *p,const char *key,bool opus)
{
    const cJSON *d=field(p,key);
    uint64_t rate,ch;
    return unique_fields(d) && SAME(str(d,"codec"),opus?"opus":"g711a") &&
        number(d,"sample_rate",&rate) && rate==(opus?16000:8000) && number(d,"channels",&ch) && ch==1;
}
#define CHECK(expr) do { if (!(expr)) goto invalid; } while (0)
static bool add_text(cJSON *obj,const char *key,const char *text)
{
    return text && cJSON_AddStringToObject(obj,key,text);
}
#define STRING(root,key,text) CHECK(add_text(root,key,text))
int xt_wire_start(const XtWireStart *cfg,char *out,size_t capacity)
{
    return xt_wire_control(cfg,XT_WC_START,NULL,out,capacity);
}
int xt_wire_control(const XtWireStart *cfg,XtSessionAction action,const XtSessionMessage *reply,
                    char *out,size_t capacity)
{
    if (!cfg) return -EINVAL;
    cJSON *root=cJSON_CreateObject(),*p;
    CHECK(root);
    if (cfg->kind==XT_W_CALL && action==XT_WC_START) {
        STRING(root,"room_id",cfg->room);
        return encode(root,out,capacity);
    }
    if (cfg->kind==XT_W_WECHAT && action==XT_WC_STOP) {
        CHECK(cJSON_AddNumberToObject(root,"reason",0));
        return encode(root,out,capacity);
    }
    if (cfg->kind!=XT_W_AI && cfg->kind!=XT_W_ROOM) goto invalid;
    bool ai=cfg->kind==XT_W_AI;
    STRING(root,"jsonrpc","2.0");
    switch (action) {
    case XT_WC_START:
        STRING(root,"method",ai?"start_session":"join_room");
        if (ai) STRING(root,"id",cfg->request);
        else CHECK(cJSON_AddNumberToObject(root,"id",1));
        p=cJSON_AddObjectToObject(root,"params");
        CHECK(p);
        STRING(p,"device_id",cfg->device);
        if (ai) STRING(p,"role_id",cfg->role);
        else STRING(p,"room_id",cfg->room);
        CHECK(audio(p,"input_audio",ai) && audio(p,"output_audio",true));
        break;
    case XT_WC_TALK:
    case XT_WC_LISTEN:
        CHECK(!ai);
        STRING(root,"method","set_mic_state");
        p=cJSON_AddObjectToObject(root,"params");
        CHECK(p);
        STRING(p,"mic_state",action==XT_WC_TALK?"speaking":"off");
        break;
    case XT_WC_STOP:
        STRING(root,"method",ai?"end_session":"leave_room");
        break;
    case XT_WC_INTERRUPT:
        CHECK(ai);
        STRING(root,"method","interrupt");
        p=cJSON_AddObjectToObject(root,"params");
        CHECK(p);
        STRING(p,"session_id",cfg->session);
        break;
    case XT_WC_PING:
        STRING(root,"method","heartbeat");
        break;
    case XT_WC_ACK:
    case XT_WC_DIAL_OK:
    case XT_WC_DIAL_FAILED:
        CHECK(reply && reply->request[0]);
        if (reply->number_id) CHECK(cJSON_AddNumberToObject(root,"id",strtod(reply->request,NULL)));
        else STRING(root,"id",reply->request);
        p=cJSON_AddObjectToObject(root,"result");
        CHECK(p);
        if (action!=XT_WC_ACK) {
            STRING(p,"status",action==XT_WC_DIAL_OK?"accepted":"rejected");
            if (action==XT_WC_DIAL_OK) {
                STRING(p,"target",reply->target);
                STRING(p,"contact_type",reply->source);
                STRING(p,"call_type",reply->video?"video":"audio");
            } else STRING(p,"reason","unavailable");
        }
        break;
    default: goto invalid;
    }
    return encode(root,out,capacity);
invalid:
    cJSON_Delete(root);
    return -EINVAL;
}
int xt_wire_reject(const XtInvite *v,const XtTransportSecret *secret,xiaotai_cloud_service_voip_reason reason,char *out,size_t capacity)
{
    if (!v || !v->wx || !v->app[0] || !v->model[0] || !v->room[0] || !secret || !secret->server[0]) return -EINVAL;
    if (reason!=XIAOTAI_CLOUD_SERVICE_VOIP_DECLINED && reason!=XIAOTAI_CLOUD_SERVICE_VOIP_BUSY) return -EINVAL;
    cJSON *root=cJSON_CreateObject();
    CHECK(root);
    STRING(root,"wx_app_id",v->app);
    STRING(root,"wx_model_id",v->model);
    STRING(root,"wx_room_id",v->room);
    STRING(root,"wx_session_token",secret->server);
    STRING(root,"wx_payload",secret->payload);
    CHECK(cJSON_AddNumberToObject(root,"hangup_reason",reason==XIAOTAI_CLOUD_SERVICE_VOIP_DECLINED?7:8));
    return encode(root,out,capacity);
invalid:
    cJSON_Delete(root);
    return -EINVAL;
}

static bool member(const cJSON *p,XtSessionMember *m)
{
    if (!unique_fields(p) || !TAKE(m->id,str(p,"participant_id"))) return false;
    TAKE(m->device,str(p,"device_id"));
    if (!TAKE(m->name,str(p,"device_name")) && !TAKE(m->name,str(p,"display_name")) &&
        !TAKE(m->name,str(p,"name")) && !TAKE(m->name,str(p,"nickname")))
        TAKE(m->name,m->device[0]?m->device:m->id);
    m->online=cJSON_IsBool(field(p,"online")) ? cJSON_IsTrue(field(p,"online")) :
        SAME(str(p,"state"),"active")?1:-1;
    m->speaking=SAME(str(p,"mic_state"),"speaking");
    return true;
}
static int room_event(const cJSON *p,const char *method,XtSessionMessage *o)
{
    if (SAME(method,"room_closed")) { o->type=XT_W_CLOSED; return 0; }
    if (!unique_fields(p)) return -EPROTO;
    if (SAME(method,"room_snapshot")) {
        const cJSON *items=field(p,"participants"),*v;
        if (!cJSON_IsArray(items)) return -EPROTO;
        cJSON_ArrayForEach(v,items) {
            if (o->count<100) {
                if (!member(v,&o->members[o->count])) return -EPROTO;
                ++o->count;
            }
            ++o->total;
        }
        o->type=XT_W_SNAPSHOT;
        return 0;
    }
    if (SAME(method,"participant_joined")) { o->type=XT_W_JOINED; p=field(p,"participant"); }
    else if (SAME(method,"participant_left")) o->type=XT_W_LEFT;
    else if (SAME(method,"participant_mic_state_changed")) o->type=XT_W_TALK;
    else return -ENOENT;
    o->count=1;
    return member(p,&o->members[0]) ? 0 : -EPROTO;
}
static int ai_event(const cJSON *root,const cJSON *p,const char *method,XtSessionMessage *o)
{
    if (field(root,"id")) {
        uint64_t id;
        if (number(root,"id",&id)) {
            snprintf(o->request,sizeof(o->request),"%llu",(unsigned long long)id);
            o->number_id=true;
        } else if (!TAKE(o->request,str(root,"id"))) return -EPROTO;
    }
    if (SAME(method,"round_start")) o->type=XT_W_BEGIN;
    else if (SAME(method,"round_end")) o->type=XT_W_END;
    else if (SAME(method,"end_session")) o->type=XT_W_ENDED;
    else if (SAME(method,"interrupt")) o->type=XT_W_INTERRUPT;
    else if (SAME(method,"caption")) {
        uint64_t speaker,mode,uid;
        if (o->request[0] || !number(p,"caption_type",&speaker) || speaker>1 ||
            !number(p,"mode",&mode) || mode>1 || !cJSON_IsBool(field(p,"is_final")) ||
            !number(p,"seq_num",&o->sequence) || !TAKE(o->text,str(p,"text"))) return -EPROTO;
        if (number(p,"utterance_id",&uid))
            snprintf(o->utterance,sizeof(o->utterance),"n:%llu",(unsigned long long)uid);
        else {
            const char *s=str(p,"utterance_id");
            if (!*s || strlen(s)+3>sizeof(o->utterance)) return -EPROTO;
            snprintf(o->utterance,sizeof(o->utterance),"s:%s",s);
        }
        o->speaker=(int)speaker;
        o->append=mode==1;
        o->final=cJSON_IsTrue(field(p,"is_final"));
        o->type=XT_W_CAPTION;
    } else if (SAME(method,"device_action")) {
        const cJSON *d=field(p,"data");
        if (!o->request[0] || !SAME(str(p,"action"),"call_contact") ||
            !unique_fields(d) || !TAKE(o->target,str(d,"target"))) return -EPROTO;
        const char *source=str(d,"contact_type"),*media=str(d,"call_type");
        if ((field(d,"contact_type") && !cJSON_IsString(field(d,"contact_type"))) ||
            (*source && !SAME(source,"wechat") && !SAME(source,"device")) ||
            (field(d,"call_type") && !SAME(media,"audio") && !SAME(media,"video"))) return -EPROTO;
        TAKE(o->source,source);
        o->video=!SAME(media,"audio");
        o->type=XT_W_DIAL;
    } else return -ENOENT;
    return 0;
}

static int parse(const XtWireStart *cfg,const cJSON *root,XtSessionMessage *out)
{
    if (cfg->kind==XT_W_CALL) {
        if (!cfg->room || !*cfg->room || !SAME(str(root,"room_id"),cfg->room)) return -ESTALE;
        out->type=XT_W_READY;
        return 0;
    }
    bool ai=cfg->kind==XT_W_AI;
    if (!SAME(str(root,"jsonrpc"),"2.0")) return -EPROTO;
    const char *method=str(root,"method");
    if (!*method) {
        uint64_t id;
        if (ai ? !cfg->request || !SAME(str(root,"id"),cfg->request) :
            !number(root,"id",&id) || id!=1) return -ESTALE;
        const cJSON *r=field(root,"result");
        if (field(root,"method") || field(root,"error") || !unique_fields(r) ||
            !TAKE(out->session,str(r,"session_id")) || !matches(r,"input_audio",ai) ||
            !matches(r,"output_audio",true)) out->type=XT_W_INVALID;
        else out->type=XT_W_READY;
        return 0;
    }
    const cJSON *p=field(root,"params");
    if (p && !unique_fields(p)) return -EPROTO;
    if (ai && field(p,"session_id") && (!cfg->session || !SAME(str(p,"session_id"),cfg->session))) return -ESTALE;
    if (!ai && field(p,"room_id") && (!cfg->room || !SAME(str(p,"room_id"),cfg->room))) return -ESTALE;
    return ai ? ai_event(root,p,method,out) : room_event(p,method,out);
}
int xt_wire_read(const XtWireStart *cfg,uint32_t word,const void *data,size_t size,XtSessionMessage *out)
{
    if (!cfg || !out) return -EINVAL;
    memset(out,0,sizeof(*out));
    if (cfg->kind==XT_W_WECHAT) {
        if (word==0x2001) out->type=XT_W_ENDED;
        else if (word==0x2000) out->type=XT_W_READY;
        else return -ENOENT;
        return 0;
    }
    uint32_t expected=cfg->kind==XT_W_AI ? 0x2100 : cfg->kind==XT_W_ROOM ? 0x2200 :
        cfg->kind==XT_W_CALL ? 0x2000 : 0;
    if (!expected || word!=expected) return -ENOENT;
    cJSON *root=document(data,size);
    if (!root) return -EPROTO;
    int rc=parse(cfg,root,out);
    cJSON_Delete(root);
    return rc;
}
