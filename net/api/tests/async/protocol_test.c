// SPDX-License-Identifier: MIT
#include "terminal_net.h"
#include "terminal_wire.h"
#include "access_store.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

static XtCloudEvent result;
static XtTransportSecret secret;
static XtSessionMessage ev;
static XtEndpoints urls;
static int notice(const char *s)
{
    memset(&result, 0, sizeof(result));
    return xt_notice_read(s, strlen(s), &result, &secret);
}
static int assignment(const char *s)
{
    return xt_cloud_decode(XT_C_ASSIGNMENT, s, strlen(s), &result, NULL);
}
int main(void)
{
    assert(assignment("{\"code\":403}") == -EIO && result.code == 403);
    const char *valid="{\"ai-srv\":\"https://x.test/a/\",\"call-srv\":\"https://x.test/c\","
        "\"mqtt-srv\":\"mqtts://b.test:8883\",\"device-srv\":\"https://dev.test\","
        "\"voip-srv\":\"https://w.test\",\"tirtc-srv\":\"https://t.test\"}";
    assert(!xt_endpoints_read(valid,strlen(valid),&urls));
    assert(!strcmp(urls.ai,"https://x.test/a") && !strcmp(urls.mqtt,"mqtts://b.test:8883"));
    assert(xt_endpoints_read(valid,strlen(valid)-1,&urls));
    assert(!notice("{\"type\":\"call_incoming\",\"channel\":\"device\",\"payload\":"
                   "{\"caller_id\":\"d2\",\"room_id\":\"r\",\"call_type\":\"audio\"}}"));
    assert(result.type==XT_C_INCOMING && !result.invite.wx && !result.invite.video);
    assert(!strcmp(result.invite.room,"r") && !strcmp(result.invite.from,"d2"));
    assert(notice("{\"type\":\"call_incoming\",\"channel\":\"device\",\"payload\":{\"caller_id\":\"d\"}}"));
    assert(notice("{\"type\":\"call_incoming\",\"channel\":\"wx\",\"payload\":{\"wx_room_id\":\"w\"}}"));
    assert(notice("{\"type\":\"call_incoming\",\"type\":\"unbind\"}"));
    assert(notice("{\"type\":\"unbind\"}trailing"));
    assert(!notice("{\"type\":\"call_incoming\",\"channel\":\"wx\",\"payload\":{\"wx_room_id\":\"w\","
                   "\"wx_call_id\":\"c1\",\"peer_id\":\"p\",\"token\":\"t\",\"wx_room_type\":\"voice\"}}"));
    assert(!strcmp(secret.peer,"p") && !strcmp(secret.token,"t"));
    assert(result.invite.wx && !result.invite.video && !strcmp(result.invite.call,"c1"));
    assert(!notice("{\"type\":\"unbind\"}") && result.type==XT_C_UNBIND);
    assert(notice("{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"d\",\"device_key\":\"k\"}}"));
    assert(result.type!=XT_C_GRANT);
    assert(!assignment("{\"code\":200,\"data\":{\"desired_state\":\"joined\",\"room_id\":\"r\","
                       "\"assignment_version\":7,\"room_code\":\"123456\"}}"));
    assert(result.assigned && result.version==7);
    assert(assignment("{\"code\":200,\"data\":{}}"));
    assert(assignment("{\"code\":200,\"data\":{\"desired_state\":\"joined\",\"room_id\":\"r\","
                      "\"assignment_version\":6.4,\"room_code\":\"123456\"}}"));
    assert(!assignment("{\"code\":200,\"data\":{\"desired_state\":\"left\",\"assignment_version\":8}}"));
    assert(!result.assigned && result.version==8);
    const char *wx="{\"code\":200,\"data\":{\"contacts\":[{\"wx_open_id\":\"id\","
                   "\"wx_app_id\":\"app\",\"wx_model_id\":\"model\",\"remark\":\"friend\"}]}}";
    assert(!xt_cloud_decode(XT_C_WX_CONTACTS,wx,strlen(wx),&result,NULL));
    assert(result.count==1 && !strcmp(result.people[0].id,"id") && result.people[0].wx);
    /* Legacy VoIP success is scoped to the two VoIP endpoints. */
    const char *list="{\"code\":0,\"data\":{\"contacts\":[{\"wx_open_id\":\"id\","
                     "\"wx_app_id\":\"app\",\"wx_model_id\":\"model\"}]}}";
    assert(!xt_cloud_decode(XT_C_WX_CONTACTS,list,strlen(list),&result,NULL));
    assert(result.count==1 && result.code==0 && result.people[0].wx);
    const char *names="{\"code\":200,\"data\":{\"contacts\":["
        "{\"device_id\":\"a\",\"device_name\":\"Kitchen\"},"
        "{\"device_id\":\"b\",\"nickname\":\"Nick\"},"
        "{\"device_id\":\"c\",\"nick_name\":\"Front\"},"
        "{\"device_id\":\"d\",\"remark\":\"Primary\",\"name\":\"Alias\"}]}}";
    assert(!xt_cloud_decode(XT_C_CONTACTS,names,strlen(names),&result,NULL));
    assert(result.count==4 && !strcmp(result.people[0].name,"Kitchen"));
    assert(!strcmp(result.people[1].name,"Nick") && !strcmp(result.people[2].name,"Front") &&
        !strcmp(result.people[3].name,"Primary"));
    assert(!xt_cloud_search(XT_C_CONTACTS,names,strlen(names),"Alias",&result));
    assert(result.count==1 && !strcmp(result.people[0].id,"d") &&
        !strcmp(result.people[0].name,"Primary") && !result.people[0].online_known);
    assert(!xt_cloud_search(XT_C_CONTACTS,names,strlen(names),"b",&result));
    assert(result.count==1 && !strcmp(result.people[0].name,"Nick"));
    assert(!xt_cloud_search(XT_C_CONTACTS,names,strlen(names),"absent",&result) && !result.count);
    assert(xt_cloud_search(XT_C_CONTACTS,names,strlen(names),"",&result));
    assert(xt_cloud_search(XT_C_CREATE,names,strlen(names),"b",&result));
    const char *dup="{\"code\":200,\"data\":{\"contacts\":["
        "{\"device_id\":\"1\",\"remark\":\"A\",\"device_name\":\"Kitchen\",\"online\":false},"
        "{\"device_id\":\"2\",\"nick_name\":\"Kitchen\",\"online\":true}]}}";
    assert(!xt_cloud_search(XT_C_CONTACTS,dup,strlen(dup),"Kitchen",&result));
    assert(result.count==2 && result.people[0].online_known && !result.people[0].online &&
        result.people[1].online_known && result.people[1].online);
    const char *zero="{\"code\":0,\"data\":{\"contacts\":[]}}";
    assert(xt_cloud_decode(XT_C_CONTACTS,zero,strlen(zero),&result,NULL));
    const char *pending="{\"code\":0,\"data\":{\"call_id\":\"outgoing\"}}";
    assert(!xt_cloud_decode(XT_C_DIAL_WX,pending,strlen(pending),&result,NULL));
    assert(!strcmp(result.invite.call,"outgoing"));
    const char *current="{\"code\":200,\"data\":{\"call_id\":\"active\"}}";
    assert(!xt_cloud_decode(XT_C_DIAL_WX,current,strlen(current),&result,NULL));
    const char *denied="{\"code\":403,\"data\":{\"call_id\":\"rejected\"}}";
    assert(xt_cloud_decode(XT_C_DIAL_WX,denied,strlen(denied),&result,NULL));
    assert(!result.invite.call[0]);
    assert(xt_cloud_decode(XT_C_DIAL_WX,zero,strlen(zero),&result,NULL));
    const char *missing="{\"code\":200,\"msg\":\"ok\"}";
    const char *empty="{\"code\":200,\"data\":null}";
    const char *invalid="{\"code\":200,\"data\":{}}";
    const char *callee="{\"code\":200,\"data\":{\"room_id\":\"r1\",\"role\":\"callee\","
                       "\"caller\":\"peer\",\"call_type\":\"video\"}}";
    assert(!xt_cloud_decode(XT_C_RECOVER,callee,strlen(callee),&result,NULL));
    assert(result.invite.video && !strcmp(result.invite.room,"r1"));
    assert(!xt_cloud_decode(XT_C_RECOVER,missing,strlen(missing),&result,NULL));
    assert(!result.invite.room[0] && !result.invite.from[0] && !result.caller);
    assert(!xt_cloud_decode(XT_C_RECOVER,empty,strlen(empty),&result,NULL));
    assert(!result.invite.room[0]);
    assert(xt_cloud_decode(XT_C_RECOVER,invalid,strlen(invalid),&result,NULL));
    assert(xt_cloud_decode(XT_C_RECOVER,denied,strlen(denied),&result,NULL));
    assert(xt_cloud_decode(XT_C_CALL,missing,strlen(missing),&result,NULL));
    char msg[2048];
    XtWireStart cfg={.kind=XT_W_AI,.request="9",.device="d",.role="r"};
    assert(xt_wire_start(&cfg,msg,sizeof(msg))>0);
    assert(strstr(msg,"start_session") && strstr(msg,"opus") && strstr(msg,"16000"));
    assert(xt_wire_start(&cfg,msg,5)<0);
    const char *ok="{\"jsonrpc\":\"2.0\",\"id\":\"9\",\"result\":{\"session_id\":\"s\","
        "\"input_audio\":{\"codec\":\"opus\",\"sample_rate\":16000,\"channels\":1},"
        "\"output_audio\":{\"codec\":\"opus\",\"sample_rate\":16000,\"channels\":1}}}";
    assert(!xt_wire_read(&cfg,0x2100,ok,strlen(ok),&ev) && ev.type==XT_W_READY);
    cfg.request="10";
    assert(xt_wire_read(&cfg,0x2100,ok,strlen(ok),&ev) || ev.type!=XT_W_READY);
    cfg.request="9";
    assert(xt_wire_read(&cfg,0x2200,ok,strlen(ok),&ev));
    const char *wrong="{\"jsonrpc\":\"2.0\",\"id\":\"9\",\"result\":{\"session_id\":\"s\"}}";
    assert(!xt_wire_read(&cfg,0x2100,wrong,strlen(wrong),&ev) && ev.type==XT_W_INVALID);
    cfg.kind=XT_W_CALL;
    cfg.room="wanted";
    const char *room="{\"room_id\":\"other\"}";
    assert(xt_wire_read(&cfg,0x2000,room,strlen(room),&ev) || ev.type!=XT_W_READY);
    puts("protocol: services, grants, invites, room versions, contacts, codec and request fences passed");
}
