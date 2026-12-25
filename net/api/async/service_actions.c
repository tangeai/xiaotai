// SPDX-License-Identifier: MIT
/* Wire operations for both the public synchronous service and the queued
 * terminal adapter. Caller holds ordinary admission, never the gate mutex. */
#include "xiaotai/port/mem.h"
#include "service_internal.h"
#include "xiaotai/api_call.h"
#include "access_store.h"
#include "fields.h"
#include "xiaotai/json.h"
#include <stdio.h>
#include <stdlib.h>

static xiaotai_api_call_op_t call_op(XtCloudOp op)
{
    switch (op) {
    case XT_C_JOIN: return XIAOTAI_API_CALL_JOIN;
    case XT_C_CREATE: return XIAOTAI_API_CALL_CREATE;
    case XT_C_ASSIGNMENT: return XIAOTAI_API_CALL_ASSIGN;
    case XT_C_ROOM_TOKEN: return XIAOTAI_API_CALL_CONNECT;
    case XT_C_PRESENCE: return XIAOTAI_API_CALL_PRESENCE;
    case XT_C_LEAVE: return XIAOTAI_API_CALL_LEAVE;
    case XT_C_ANSWER: return XIAOTAI_API_CALL_INFO;
    case XT_C_CALL: return XIAOTAI_API_CALL_REQUEST;
    case XT_C_REJECT: return XIAOTAI_API_CALL_REJECT;
    case XT_C_CANCEL: return XIAOTAI_API_CALL_CANCEL;
    case XT_C_HANGUP: return XIAOTAI_API_CALL_HANGUP;
    default: return XIAOTAI_API_CALL_INVALID;
    }
}
static const char *path_for(XtCloudOp op)
{
    switch (op) {
    case XT_C_WX_CONTACTS: return "/v1/voip/device/contacts";
    case XT_C_DIAL_WX: return "/v1/voip/device/call";
    case XT_C_RECOVER: return "/v1/call/room";
    default: return xiaotai_api_call_path(call_op(op));
    }
}
static int payload(const XtService *s,const XtCloudJob *q,char *out,size_t cap,size_t *size)
{
    *size=0;
    if (q->op==XT_C_RECOVER || q->op==XT_C_WX_CONTACTS) return XIAOTAI_OK;
    if (q->op!=XT_C_DIAL_WX) {
        xiaotai_api_call_t call={.op=call_op(q->op),.code=q->code,.password=q->password,
            .room=q->room,.peer=q->person.id,.session=q->session,.version=(int64_t)q->version,
            .video=q->video,.reason=q->reason};
        if (q->op==XT_C_JOIN || q->op==XT_C_CREATE) call.open_room=!q->password[0];
        /* A stopped RTC leg keeps the durable group assignment. */
        if (q->op==XT_C_ROOM_TOKEN) call.state=XIAOTAI_API_ROOM_CONNECTING;
        if (q->op==XT_C_PRESENCE)
            call.state=q->presence==XIAOTAI_CLOUD_SERVICE_JOINED?XIAOTAI_API_ROOM_JOINED:XIAOTAI_API_ROOM_SUSPENDED;
        return xiaotai_api_call_encode(&call,out,cap,size);
    }
    xiaotai_json_writer_t w;
    xiaotai_json_writer_init(&w,out,cap);
    xiaotai_json_object_begin(&w,NULL);
    xiaotai_json_put_string(&w,"device_id",s->device_id);
    xiaotai_json_put_string(&w,"wx_app_id",q->person.app);
    xiaotai_json_put_string(&w,"wx_model_id",q->person.model);
    xiaotai_json_put_string(&w,"wx_user_openid",q->person.id);
    xiaotai_json_put_string(&w,"wx_room_type",q->video?"video":"voice");
    xiaotai_json_put_int(&w,"wx_version_type",0);
    /* Same voice and two-way video defaults as xiaotai_cloud_service_voip_call. */
    xiaotai_json_put_int(&w,"calling_timeout_sec",30);
    xiaotai_json_put_int(&w,"wx_caller_camera_status",q->video?0:1);
    xiaotai_json_put_int(&w,"wx_listener_camera_status",q->video?0:1);
    xiaotai_json_object_end(&w);
    return xiaotai_json_writer_end(&w,size);
}
static int request(XtService *s,const XtCloudJob *job,XtCloudEvent *out)
{
    const char *base=job->op==XT_C_AI ? s->endpoints.ai :
        job->op==XT_C_WX_CONTACTS || job->op==XT_C_DIAL_WX ? s->endpoints.voip :
        s->endpoints.call;
    XtOrigin origin;
    xiaotai_api_t api=xt_http_api(s,&origin,base);
    xiaotai_api_result_t result={0};
    char body[2048];
    int rc;
    size_t size=0;
    XtTransportSecret secret={0};
    if (job->op==XT_C_AI) {
        xiaotai_api_ai_t ai={0};
        rc=xiaotai_api_ai_token(&api,origin.canonical,s->token,&ai,&result);
        if (!rc) {
            TAKE(secret.token,ai.token);
            TAKE(secret.peer,ai.peer);
            TAKE(secret.role,ai.role);
        }
        xt_service_wipe(&ai,sizeof(ai));
    } else if (job->op==XT_C_CONTACTS) {
        rc=xiaotai_api_contacts(&api,origin.canonical,s->token,&size,&result);
    } else if (job->op==XT_C_WX_CONTACTS || job->op==XT_C_DIAL_WX) {
        /* The VoIP envelope is decoded below for both GET and POST. The
         * ordinary session API requires code 200 and a small JSON envelope. */
        size_t n=0;
        rc=payload(s,job,body,sizeof(body),&n);
        if (!rc) {
            char bearer[sizeof(s->token)+8];
            snprintf(bearer,sizeof(bearer),"Bearer %s",s->token);
            xiaotai_api_header_t headers[]={{"Authorization",bearer},{"Content-Type","application/json"}};
            xiaotai_api_request_t req={.method=n?XIAOTAI_API_POST:XIAOTAI_API_GET,
                .headers=headers,.header_count=n?2u:1u,.body=n?body:NULL,.body_size=n,
                .path=path_for(job->op),.timeout_ms=s->options.http_ms};
            xiaotai_api_reply_t res={.body=s->reply->bytes,.capacity=sizeof(s->reply->bytes)};
            rc=xt_http_exchange(&origin,&req,&res);
            xt_service_wipe(bearer,sizeof(bearer));
            result.status=res.status;
            if (!rc && (res.status!=200 || res.redirect)) rc=-EIO;
            if (!rc && (!res.size || res.size>res.capacity)) rc=XIAOTAI_ERR_INVALID_RESPONSE;
            if (!rc) size=res.size;
        }
        xt_service_wipe(body,sizeof(body));
    } else {
        const char *path=path_for(job->op);
        if (!path) return -EINVAL;
        size_t n=0;
        rc=payload(s,job,body,sizeof(body),&n);
        if (!rc) rc=xiaotai_api_session(&api,origin.canonical,path,s->token,n?body:NULL,n,&size,&result);
        xt_service_wipe(body,sizeof(body));
    }
    if (!rc && size) {
        if ((job->op==XT_C_CONTACTS || job->op==XT_C_WX_CONTACTS) && job->contact_query[0])
            rc=xt_cloud_search(job->op,s->reply->bytes,size,job->contact_query,out);
        else rc=xt_cloud_decode(job->op,s->reply->bytes,size,out,&secret);
        if (rc==-EPROTO) rc=XIAOTAI_ERR_INVALID_RESPONSE;
        if (!rc && job->op!=XT_C_RECOVER && strlen(out->room)>63) rc=XIAOTAI_ERR_INVALID_RESPONSE;
    }
    if (!rc && (job->op==XT_C_AI || job->op==XT_C_ANSWER || job->op==XT_C_ROOM_TOKEN)) {
        XtSessionKind kind=job->op==XT_C_AI?XT_W_AI:job->op==XT_C_ANSWER?XT_W_CALL:XT_W_ROOM;
        if (kind==XT_W_CALL) TAKE(secret.peer,job->person.id);
        if (!secret.peer[0] || !secret.token[0]) rc=XIAOTAI_ERR_INVALID_RESPONSE;
        else rc=xt_access_issue(s->tag,s->epoch,kind,kind==XT_W_AI?"":job->room,&secret,&out->access.ref);
        if (rc==-ENOSPC) rc=XIAOTAI_ERR_NO_MEM;
    }
    xt_secret_clear(&secret);
    if (!rc && job->op==XT_C_LEAVE) xt_access_revoke_room(s->tag,XT_W_ROOM,job->room);
    if (!rc && (job->op==XT_C_HANGUP || job->op==XT_C_CANCEL))
        xt_access_revoke_room(s->tag,XT_W_CALL,job->room);
    if (!rc && job->op==XT_C_LEAVE &&
        (out->version<=job->version || (out->room[0] && !SAME(job->room,out->room)))) rc=XIAOTAI_ERR_INVALID_RESPONSE;
    out->status=result.status;
    if (result.has_code) out->code=(int)result.code;
    return rc;
}

/* Validate again at the service entry. This covers queued requests as well
 * as direct calls and keeps malformed values away from JSON encoders. */
static int text(const char *value,size_t max,const char *alphabet)
{
    size_t len=0;
    while (len<=max && value[len]) ++len;
    if (len>max) return XIAOTAI_ERR_INVALID_SIZE;
    if (!len || (alphabet && (len!=max || strspn(value,alphabet)!=max)))
        return XIAOTAI_ERR_INVALID_ARG;
    for (size_t i=0;i<len;++i)
        if ((unsigned char)value[i]<32 || value[i]==127) return XIAOTAI_ERR_INVALID_ARG;
    return XIAOTAI_OK;
}
static int validate(const XtCloudJob *q)
{
    int rc=0;
    switch (q->op) {
    case XT_C_JOIN: case XT_C_CREATE:
        if (q->op==XT_C_JOIN) rc=text(q->code,6,"0123456789");
        if (rc || !q->password[0]) return rc;
        return text(q->password,4,"0123456789");
    case XT_C_ROOM_TOKEN: case XT_C_PRESENCE: case XT_C_LEAVE:
        if (!q->version || q->version>9007199254740991ULL) return XIAOTAI_ERR_INVALID_ARG;
        if (q->op!=XT_C_LEAVE) {
            rc=text(q->session,32,"0123456789abcdefABCDEF");
            if (rc) return rc;
            if (q->op==XT_C_PRESENCE && q->presence!=XIAOTAI_CLOUD_SERVICE_JOINED &&
                q->presence!=XIAOTAI_CLOUD_SERVICE_LEFT) return XIAOTAI_ERR_INVALID_ARG;
        }
        return text(q->room,63,NULL);
    case XT_C_CALL: case XT_C_ANSWER:
        rc=text(q->person.id,64,NULL);
        if (!rc && q->op==XT_C_ANSWER) rc=text(q->room,63,NULL);
        return rc;
    case XT_C_REJECT: case XT_C_CANCEL: case XT_C_HANGUP:
        if (q->op==XT_C_REJECT && !memchr(q->reason,0,sizeof(q->reason))) return XIAOTAI_ERR_INVALID_SIZE;
        return text(q->room,63,NULL);
    case XT_C_DIAL_WX:
        rc=text(q->person.id,sizeof(q->person.id)-1,NULL);
        if (!rc) rc=text(q->person.app,sizeof(q->person.app)-1,NULL);
        return rc?rc:text(q->person.model,sizeof(q->person.model)-1,NULL);
    case XT_C_CONTACTS: case XT_C_WX_CONTACTS:
        return q->contact_query[0]?text(q->contact_query,sizeof(q->contact_query)-1,NULL):XIAOTAI_OK;
    case XT_C_AI: case XT_C_RECOVER: case XT_C_ASSIGNMENT:
        return XIAOTAI_OK;
    default: return XIAOTAI_ERR_INVALID_ARG;
    }
}

/* One rejected call can run beside the sole ordinary caller. A live reject
 * pins immutable login fields until release, including on allocation error. */
int xt_service_reject_acquire(XtService *s)
{
    if (!s) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_mutex_lock(&s->gate,XIAOTAI_WAIT_FOREVER);
    int rc=s->closing?XIAOTAI_ERR_INVALID_STATE:s->changing || s->rejecting?XIAOTAI_ERR_BUSY:
        !s->logged_in?XIAOTAI_ERR_INVALID_STATE:XIAOTAI_OK;
    if (!rc) s->rejecting=true;
    xiaotai_mutex_unlock(&s->gate);
    return rc;
}
void xt_service_reject_release(XtService *s)
{
    xiaotai_mutex_lock(&s->gate,XIAOTAI_WAIT_FOREVER);
    s->rejecting=false;
    xiaotai_mutex_unlock(&s->gate);
}
int xt_service_reject_send(XtService *s,const XtCloudJob *job,XtCloudEvent *out)
{
    int rc=validate(job);
    if (rc) return rc;
    char *response=xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof(s->reply->bytes));
    if (!response) return XIAOTAI_ERR_NO_MEM;
    XtOrigin origin;
    xiaotai_api_t api=xt_http_api(s,&origin,s->endpoints.call);
    api.body=response;
    char body[1024];
    xiaotai_api_result_t result={0};
    size_t size=0;
    size_t n=0;
    rc=payload(s,job,body,sizeof(body),&n);
    if (!rc) rc=xiaotai_api_session(&api,origin.canonical,path_for(XT_C_REJECT),s->token,
                                    body,n,&size,&result);
    if (out) {
        out->status=result.status;
        if (result.has_code) out->code=(int)result.code;
    }
    if (!rc) xt_access_revoke_room(s->tag,XT_W_CALL,job->room);
    xt_service_wipe(body,sizeof(body));
    xt_service_wipe(response,sizeof(s->reply->bytes));
    xt_service_wipe(&result,sizeof(result));
    xiaotai_mem_free(response);
    return rc;
}

static void standalone(void *argument)
{
    XtService *s=argument;
    XtCloudEvent event;
    while (!atomic_load(&s->quit)) {
        if (xt_service_room_tick(s,&event)) xt_service_wipe(&event,sizeof(event));
        xiaotai_delay_ms(25);
    }
}
static bool current_link(XtService *s,const XtCloudJob *q)
{
    return s->room.version==q->version && SAME(s->room.id,q->room) && SAME(s->room.session,q->session);
}
static void clear_room(XtService *s)
{
    if (s->room.id[0]) xt_access_revoke_room(s->tag,XT_W_ROOM,s->room.id);
    memset(&s->room,0,sizeof(s->room));
}
static int ordinary(XtService *s,const XtCloudJob *q,XtCloudEvent *out)
{
    if (!s->logged_in || xt_service_cancelled(s)) return XIAOTAI_ERR_INVALID_STATE;
    int rc=validate(q);
    if (rc) return rc;
    bool presence=q->op==XT_C_PRESENCE;
    bool joined=presence && q->presence==XIAOTAI_CLOUD_SERVICE_JOINED;
    if (presence) {
        if (!current_link(s,q)) {
            /* A late suspension must not cancel the replacement link. */
            out->code=40921;
            return XIAOTAI_ERR_INVALID_STATE;
        }
        if (joined && !s->pumped && !s->renewal &&
            xt_worker_start(&s->renewal,standalone,s,512*1024,XT_WORKER_NORMAL)) return XIAOTAI_ERR_NO_MEM;
        if (!joined) {
            s->room.next=0;
            xt_access_revoke_room(s->tag,XT_W_ROOM,q->room);
        }
    }
    if (q->op==XT_C_LEAVE && q->version==s->room.version && SAME(q->room,s->room.id)) clear_room(s);
    rc=request(s,q,out);
    xt_service_wipe(s->reply->bytes,sizeof(s->reply->bytes));
    if (!rc && q->op==XT_C_ROOM_TOKEN) {
        memset(&s->room,0,sizeof(s->room));
        TAKE(s->room.id,q->room);
        TAKE(s->room.session,q->session);
        s->room.version=q->version;
        s->room.heartbeat=out->access.heartbeat_s;
        /* Never let a slow server hint push renewal past the lease. */
        if (s->room.heartbeat>=out->lease_seconds) s->room.heartbeat=out->lease_seconds/2;
    }
    if (!rc && (q->op==XT_C_ASSIGNMENT || q->op==XT_C_JOIN || q->op==XT_C_CREATE) &&
        s->room.id[0] && out->version>=s->room.version &&
        (!out->assigned || !SAME(out->room,s->room.id) || out->version!=s->room.version)) clear_room(s);
    if (joined) {
        if (out->code==40400 || out->code==40921) clear_room(s);
        else {
            s->room.serial=q->serial;
            s->room.next=xiaotai_time_us()+(rc?2000000LL:1000000LL*s->room.heartbeat);
        }
    } else if (presence && !rc) clear_room(s);
    return rc;
}

int xt_service_execute(XtService *s,const XtCloudJob *job,XtCloudEvent *out)
{
    if (!job || !out) return XIAOTAI_ERR_INVALID_ARG;
    if (job->op==XT_C_REJECT) {
        int rc=xt_service_reject_acquire(s);
        if (rc) return rc;
        rc=xt_service_reject_send(s,job,out);
        xt_service_reject_release(s);
        return rc;
    }
    int rc=xt_service_begin(s,false);
    if (rc) return rc;
    return xt_service_end(s,ordinary(s,job,out));
}
bool xt_service_room_tick(XtService *s,XtCloudEvent *out)
{
    int64_t now=xiaotai_time_us();
    if (!xiaotai_mutex_lock(&s->gate,0)) return false;
    /* Test busy first. Apart from admission, room state belongs exclusively
     * to the current ordinary operation and is published by service_end. */
    bool due=!s->closing && !s->busy && s->room.next && now>=s->room.next;
    if (due) s->busy=true;
    xiaotai_mutex_unlock(&s->gate);
    if (!due) return false;
    XtCloudJob q={.op=XT_C_PRESENCE,.epoch=s->epoch,.serial=s->room.serial,
                  .version=s->room.version,.presence=XIAOTAI_CLOUD_SERVICE_JOINED};
    TAKE(q.room,s->room.id);
    TAKE(q.session,s->room.session);
    memset(out,0,sizeof(*out));
    int rc=ordinary(s,&q,out);
    out->epoch=q.epoch;
    out->serial=q.serial;
    out->type=q.op;
    out->error=rc;
    xt_service_end(s,rc);
    return true;
}
