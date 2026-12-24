// SPDX-License-Identifier: MIT
#include "xiaotai/terminal_net.h"
#include "xiaotai/discovery.h"
#include "xiaotai/api.h"
#include "fields.h"
#include "access_store.h"
#include <stdio.h>

/* The default sample's URL normalizer deliberately returns a plain HTTP
 * address. Validate its authority and path, but restore the received scheme
 * before any transport operation. Never follow a redirect with credentials. */
int xt_endpoints_read(const char *data, size_t size, XtEndpoints *out)
{
    static const char *const names[]={"device","call","ai","voip","mqtt","tirtc","recognition"};
    xiaotai_discovery_t parsed;
    if (!out || xiaotai_discovery_parse(data,size,names,6,&parsed)) return -EINVAL;
    cJSON *root=document(data,size);
    if (!root) return -EINVAL;
    XtEndpoints urls={0};
    char *dest[]={urls.device,urls.call,urls.ai,urls.voip,urls.mqtt,urls.rtc,urls.recognition};
    int rc=-EPROTO;
    for (unsigned i=0;i<7;++i) {
        const char *normalized=xiaotai_discovery_find(&parsed,names[i]);
        if (!normalized && i==6) continue;
        if (!normalized) goto done;
        char key[32];
        snprintf(key,sizeof(key),"%s-srv",names[i]);
        const char *raw=str(root,key);
        if (!*raw) goto done;
        if (i==4) {
            if (!copy_field(dest[i],XT_C_ADDRESS,normalized) ||
                (strncmp(raw,"mqtts://",8) && strncmp(raw,"mqtt://",7))) goto done;
            continue;
        }
        bool secure=!strncmp(raw,"https://",8);
        if (!secure && strncmp(raw,"http://",7)) goto done;
        if (strncmp(normalized,"http://",7)) goto done;
        int written=snprintf(dest[i],XT_C_ADDRESS,"%s%s",secure || i==6 ?
                             "https://" : "http://",normalized+7);
        if (written<0 || written>=XT_C_ADDRESS) goto done;
    }
    *out=urls;
    rc=0;
done:
    cJSON_Delete(root);
    return rc;
}

static int assignment(const cJSON *data,XtCloudEvent *out)
{
    if (!cJSON_IsString(field(data,"desired_state")) ||
        !number(data,"assignment_version",&out->version)) return -EPROTO;
    const char *state=str(data,"desired_state"), *code=str(data,"room_code");
    if (SAME(state,"joined")) {
        if (!out->version || !TAKE(out->room,str(data,"room_id")) ||
            strlen(code)!=6 || strspn(code,"0123456789")!=6) return -EPROTO;
        TAKE(out->room_code,code);
        out->assigned=true;
        return 0;
    }
    if (out->type==XT_C_CREATE || out->type==XT_C_JOIN) return -EPROTO;
    if (SAME(state,"left") && out->version) return 0;
    if (!*state && !out->version && cJSON_IsString(field(data,"room_id")) &&
        cJSON_IsString(field(data,"room_code")) && !str(data,"room_id")[0] && !*code) return 0;
    return -EPROTO;
}
static int contacts(const cJSON *data,XtCloudEvent *out,bool wx,const char *query)
{
    static const char *const names[]={"remark","device_name","name","nickname","nick_name"};
    const cJSON *items=field(data,"contacts");
    if (!cJSON_IsArray(items)) return -EPROTO;
    if (query && cJSON_GetArraySize(items)>256) return -EOVERFLOW;
    const cJSON *v;
    cJSON_ArrayForEach(v,items) {
        if (!query && out->count>=XT_C_MAX_PEOPLE) break;
        if (!unique_fields(v)) return -EPROTO;
        const char *id=str(v,wx?"wx_open_id":"device_id");
        XtPerson candidate={.wx=wx};
        bool match=!query || SAME(id,query);
        for (size_t i=0;i<sizeof(names)/sizeof(names[0]);++i) {
            const char *name=str(v,names[i]);
            if (query && SAME(name,query)) match=true;
            if (!candidate.name[0] && *name) TAKE(candidate.name,name);
        }
        if (!match) continue;
        if (!TAKE(candidate.id,id) || (wx && (!TAKE(candidate.app,str(v,"wx_app_id")) ||
                !TAKE(candidate.model,str(v,"wx_model_id"))))) {
            if (query) return -EPROTO;
            continue;
        }
        if (!candidate.name[0]) TAKE(candidate.name,id);
        candidate.online_known=wx || field(v,"online")!=NULL;
        candidate.online=wx || cJSON_IsTrue(field(v,"online"));
        if (query) {
            if (out->count>=XT_C_MAX_PEOPLE) return -EOVERFLOW;
            out->people[out->count++]=candidate;
            continue;
        }
        bool exists=false;
        for (unsigned i=0;i<out->count;++i)
            if (SAME(candidate.id,out->people[i].id)) { exists=true; break; }
        if (!exists) out->people[out->count++]=candidate;
    }
    return query || out->count || !items->child ? 0 : -EPROTO;
}
static int decode(const cJSON *data,XtCloudEvent *out,XtTransportSecret *secret,const char *query)
{
    /* GET /v1/call/room reports no active room as omitted data or null.
     * Other operations and non-empty recovery objects remain strict. */
    if (out->type==XT_C_RECOVER && (!data || cJSON_IsNull(data))) return 0;
    if (out->type==XT_C_HANGUP || out->type==XT_C_CANCEL ||
        out->type==XT_C_REJECT || out->type==XT_C_PRESENCE) return 0;
    if (!unique_fields(data)) return -EPROTO;
    switch (out->type) {
    case XT_C_CONTACTS:
    case XT_C_WX_CONTACTS:
        return contacts(data,out,out->type==XT_C_WX_CONTACTS,query);
    case XT_C_CALL:
        return TAKE(out->room,str(data,"room_id")) ? 0 : -EPROTO;
    case XT_C_DIAL_WX:
        return TAKE(out->invite.call,str(data,"call_id")) ? 0 : -EPROTO;
    case XT_C_ANSWER:
        return secret && TAKE(secret->token,str(data,"token")) ? 0 : -EPROTO;
    case XT_C_ASSIGNMENT:
    case XT_C_JOIN:
    case XT_C_CREATE:
        return assignment(data,out);
    case XT_C_LEAVE:
        return (!field(data,"room_id") || (cJSON_IsString(field(data,"room_id")) &&
            (!str(data,"room_id")[0] || TAKE(out->room,str(data,"room_id"))))) &&
            SAME(str(data,"desired_state"),"left") &&
            number(data,"assignment_version",&out->version) && out->version ? 0 : -EPROTO;
    case XT_C_ROOM_TOKEN: {
        uint64_t seconds;
        out->access.heartbeat_s=number(data,"heartbeat_seconds",&seconds) && seconds>0 && seconds<=300
            ? (unsigned)seconds : 30;
        out->lease_seconds=number(data,"lease_seconds",&seconds) && seconds>2 && seconds<=86400
            ? (unsigned)seconds : 45;
        return secret && TAKE(secret->peer,str(data,"peer_id")) &&
            TAKE(secret->token,str(data,"token")) ? 0 : -EPROTO;
    }
    case XT_C_RECOVER:
        out->caller=SAME(str(data,"role"),"caller");
        if (!out->caller && !SAME(str(data,"role"),"callee")) return -EPROTO;
        if (!TAKE(out->invite.room,str(data,"room_id"))) return -EPROTO;
        if (!out->caller && !TAKE(out->invite.from,str(data,"caller"))) return -EPROTO;
        TAKE(out->invite.name,out->invite.from);
        out->invite.video=SAME(str(data,"call_type"),"video");
        return 0;
    default:
        return -EINVAL;
    }
}
static int envelope(XtCloudOp op,const char *data,size_t size,XtCloudEvent *out,
                    XtTransportSecret *secret,const char *query)
{
    if (!out) return -EINVAL;
    memset(out,0,sizeof(*out));
    out->type=op;
    cJSON *root=document(data,size);
    if (!root) return -EPROTO;
    uint64_t code;
    int rc=-EPROTO;
    if (number(root,"code",&code) && code<=INT32_MAX) {
        out->code=(int)code;
        /* Device VoIP reports zero (also 200 on the newer endpoint).
         * Keep the regular call, identity and room contracts strict. */
        bool voip=op==XT_C_WX_CONTACTS || op==XT_C_DIAL_WX;
        bool ok=code==XIAOTAI_API_CODE_OK || (voip && code==0);
        rc=ok ? decode(field(root,"data"),out,secret,query) : -EREMOTEIO;
    }
    cJSON_Delete(root);
    return rc;
}

int xt_cloud_decode(XtCloudOp op,const char *data,size_t size,XtCloudEvent *out,XtTransportSecret *secret)
{
    return envelope(op,data,size,out,secret,NULL);
}

int xt_cloud_search(XtCloudOp op,const char *data,size_t size,const char *query,XtCloudEvent *out)
{
    if ((op!=XT_C_CONTACTS && op!=XT_C_WX_CONTACTS) || !query || !*query) return -EINVAL;
    return envelope(op,data,size,out,NULL,query);
}

static int incoming(const cJSON *p,XtInvite *v,XtTransportSecret *secret)
{
    if (!v->wx) {
        if (!TAKE(v->from,str(p,"caller_id")) || !TAKE(v->room,str(p,"room_id"))) return -EPROTO;
        if (!TAKE(v->name,str(p,"caller_name"))) TAKE(v->name,v->from);
        v->video=SAME(str(p,"call_type"),"video");
        return 0;
    }
    if (!TAKE(v->room,str(p,"wx_room_id")) || !secret || !TAKE(secret->peer,str(p,"peer_id")) ||
        !TAKE(secret->token,str(p,"token"))) return -EPROTO;
#define OPTIONAL(dst,key) do { if (field(p,key) && (!cJSON_IsString(field(p,key)) || \
        (str(p,key)[0] && !TAKE(dst,str(p,key))))) return -EPROTO; } while (0)
    OPTIONAL(v->from,"wx_user_openid");
    OPTIONAL(v->call,"wx_call_id");
    OPTIONAL(v->sender,"wx_from");
    OPTIONAL(v->app,"wx_app_id");
    OPTIONAL(v->model,"wx_model_id");
    OPTIONAL(secret->server,"wx_server_token");
    OPTIONAL(secret->payload,"wx_payload");
#undef OPTIONAL
    if (!TAKE(v->name,str(p,"wx_user_remark")) && !TAKE(v->name,str(p,"remark")) &&
        !TAKE(v->name,str(p,"wx_user_nickname"))) TAKE(v->name,v->from);
    v->video=!SAME(str(p,"wx_room_type"),"voice");
    return 0;
}
static int notice(const cJSON *root,XtCloudEvent *out,XtTransportSecret *secret)
{
    const char *type=str(root,"type"), *channel=str(root,"channel");
    const cJSON *p=field(root,"payload");
    if (cJSON_IsObject(p) && !unique_fields(p)) return -EPROTO;
    /* Credentials are accepted only on the separate temporary connection. */
    if (SAME(type,"auth_grant")) return -EPERM;
    if (SAME(type,"unbind")) out->type=XT_C_UNBIND;
    else if (SAME(type,"room_assignment_changed") || SAME(type,"room_closed")) {
        if (!number(root,"assignment_version",&out->version) || !out->version) return -EPROTO;
        out->type=SAME(type,"room_closed") ? XT_C_ROOM_CLOSED : XT_C_ROOM_CHANGE;
        if (out->type==XT_C_ROOM_CLOSED && !TAKE(out->room,str(root,"room_id"))) return -EPROTO;
    } else if ((SAME(channel,"recognition") && SAME(type,"recognition_result")) ||
               SAME(type,"recognition_config_changed")) out->type=XT_C_RECOGNITION;
    else {
        bool wx=SAME(channel,"wx");
        if (!wx && !SAME(channel,"device")) return -ENOENT;
        out->invite.wx=wx;
        if (SAME(type,"callers_update")) out->type=XT_C_REFRESH;
        else if (SAME(type,"call_incoming")) {
            out->type=XT_C_INCOMING;
            return incoming(p,&out->invite,secret);
        } else if ((wx && SAME(type,"call_cancel")) ||
                   (!wx && (SAME(type,"room_cancel") || SAME(type,"call_reject")))) {
            out->type=XT_C_CALL_END;
            if (!TAKE(out->invite.room,str(p,wx?"wx_room_id":"room_id"))) return -EPROTO;
        } else if (!wx && SAME(type,"callee_answered")) {
            out->type=XT_C_ANSWERED;
            if (!TAKE(out->invite.room,str(p,"room_id")) ||
                !TAKE(out->invite.from,str(p,"callee_id"))) return -EPROTO;
        } else return -ENOENT;
    }
    return 0;
}
int xt_notice_read(const char *data,size_t size,XtCloudEvent *out,XtTransportSecret *secret)
{
    if (!out) return -EINVAL;
    memset(out,0,sizeof(*out));
    cJSON *root=document(data,size);
    if (!root) return -EPROTO;
    int rc=notice(root,out,secret);
    cJSON_Delete(root);
    return rc;
}
