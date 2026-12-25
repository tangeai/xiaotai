// SPDX-License-Identifier: MIT
#pragma once
/* Exercise the real dispatcher with borrowed and malformed inputs. These
 * local builders are test fixtures, never a second public service ABI. */
#include "service_internal.h"
#include <string.h>

typedef xiaotai_cloud_service_link RoomLink;
typedef xiaotai_cloud_service_room RoomInfo;
typedef xiaotai_cloud_service_access Access;

static int copy(char *dest,const char *value,size_t max)
{
    if (!value || !value[0]) return XIAOTAI_ERR_INVALID_ARG;
    size_t n=0;
    while (n<=max && value[n]) ++n;
    if (n>max) return XIAOTAI_ERR_INVALID_SIZE;
    memcpy(dest,value,n+1);
    return XIAOTAI_OK;
}
static int assign(XtService *s,XtCloudOp op,const char *code,const char *password)
{
    XtCloudJob q={.op=op};
    XtCloudEvent result={0};
    int rc=op==XT_C_JOIN?copy(q.code,code,6):XIAOTAI_OK;
    if (!rc) rc=copy(q.password,password,4);
    if (!rc) rc=xt_service_execute(s,&q,&result);
    xt_service_wipe(&q,sizeof(q));
    return rc;
}
static int test_room_join(XtService *s,const char *code,const char *password)
{
    return assign(s,XT_C_JOIN,code,password);
}
static int test_room_create(XtService *s,const char *password)
{
    return assign(s,XT_C_CREATE,NULL,password);
}
static int test_room_assignment(XtService *s,RoomInfo *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out=(RoomInfo){0};
    XtCloudEvent result={0};
    int rc=xt_service_execute(s,&(XtCloudJob){.op=XT_C_ASSIGNMENT},&result);
    if (!rc) {
        out->version=(int64_t)result.version;
        out->assigned=result.assigned;
        if (result.assigned) {
            memcpy(out->id,result.room,strlen(result.room)+1);
            memcpy(out->code,result.room_code,strlen(result.room_code)+1);
        }
    }
    return rc;
}
static int room(XtCloudJob *q,const RoomInfo *info)
{
    if (!info || info->version<=0) return XIAOTAI_ERR_INVALID_ARG;
    q->version=(uint64_t)info->version;
    return copy(q->room,info->id,63);
}
static int link_fields(XtCloudJob *q,const RoomLink *link)
{
    if (!link) return XIAOTAI_ERR_INVALID_ARG;
    int rc=room(q,&link->room);
    return rc?rc:copy(q->session,link->session_id,32);
}
static int test_room_connect(XtService *s,const RoomLink *link,Access *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out=(Access){0};
    XtCloudJob q={.op=XT_C_ROOM_TOKEN};
    XtCloudEvent result={0};
    int rc=link_fields(&q,link);
    if (!rc) rc=xt_service_execute(s,&q,&result);
    if (!rc) *out=result.access;
    return rc;
}
static int test_room_presence(XtService *s,const RoomLink *link,xiaotai_cloud_service_state state)
{
    if (state!=XIAOTAI_CLOUD_SERVICE_JOINED && state!=XIAOTAI_CLOUD_SERVICE_LEFT)
        return XIAOTAI_ERR_INVALID_ARG;
    XtCloudJob q={.op=XT_C_PRESENCE};
    XtCloudEvent result={0};
    /* Suspend the RTC session without leaving the durable assignment. */
    q.presence=state;
    int rc=link_fields(&q,link);
    return rc?rc:xt_service_execute(s,&q,&result);
}
static int test_room_leave(XtService *s,const RoomInfo *info)
{
    XtCloudJob q={.op=XT_C_LEAVE};
    XtCloudEvent result={0};
    int rc=room(&q,info);
    return rc?rc:xt_service_execute(s,&q,&result);
}
static int test_call_info(XtService *s,const char *peer,const char *id,Access *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out=(Access){0};
    XtCloudJob q={.op=XT_C_ANSWER};
    XtCloudEvent result={0};
    int rc=copy(q.person.id,peer,64);
    if (!rc) rc=copy(q.room,id,63);
    if (!rc) rc=xt_service_execute(s,&q,&result);
    if (!rc) *out=result.access;
    return rc;
}
static int test_call_request(XtService *s,const char *peer,bool video,char *id,size_t cap)
{
    if (!id) return XIAOTAI_ERR_INVALID_ARG;
    if (cap) id[0]=0;
    /* Dial has a side effect. Refuse undersized output before the POST. */
    if (cap<64) return XIAOTAI_ERR_INVALID_SIZE;
    XtCloudJob q={.op=XT_C_CALL,.video=video};
    XtCloudEvent result={0};
    int rc=copy(q.person.id,peer,64);
    if (!rc) rc=xt_service_execute(s,&q,&result);
    if (!rc) memcpy(id,result.room,strlen(result.room)+1);
    return rc;
}
static int finish(XtService *s,XtCloudOp op,const char *id)
{
    XtCloudJob q={.op=op};
    XtCloudEvent result={0};
    int rc=copy(q.room,id,63);
    if (!rc) rc=xt_service_execute(s,&q,&result);
    xt_service_wipe(&q,sizeof(q));
    xt_service_wipe(&result,sizeof(result));
    return rc;
}
static int test_call_reject(XtService *s,const char *id)
{
    return finish(s,XT_C_REJECT,id);
}
static int test_call_cancel(XtService *s,const char *id)
{
    return finish(s,XT_C_CANCEL,id);
}
static int test_call_hangup(XtService *s,const char *id)
{
    return finish(s,XT_C_HANGUP,id);
}

static int test_profile(XtService *s,const xiaotai_cloud_service_profile_fields *fields)
{
    return xt_service_profile(s,fields,NULL);
}
