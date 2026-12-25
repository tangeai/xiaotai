// SPDX-License-Identifier: MIT
/* Contract fault injection. Completion can enter a callback even before
 * subscribe/publish has returned the identifier to the service worker. */
#include "service_internal.h"
#include "xiaotai/cloud_service.h"
#include "xiaotai/api.h"
#include "xiaotai/port/mqtt.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/mem.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* Observe placement of the two control blocks containing OS synchronization
 * objects and inject failures into the separate payload allocations. */
static bool fail_payload;
static void *control;
void *__real_xiaotai_mem_calloc(xiaotai_mem_kind_t, size_t, size_t);
void *__wrap_xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size)
{
    if (fail_payload && kind == XIAOTAI_MEM_BULK) {
        fail_payload = false;
        return NULL;
    }
    void *p = __real_xiaotai_mem_calloc(kind, count, size);
    if (kind == XIAOTAI_MEM_INTERNAL) {
        assert(count * size < 16384);
        control = p;
    }
    return p;
}

typedef XtService Session;
typedef xiaotai_cloud_service_grant_ref Ref;
typedef xiaotai_cloud_service_identity Identity;
typedef xiaotai_cloud_service_bind_reason Reason;
typedef xiaotai_cloud_service_delivery Delivery;
#define OK XIAOTAI_OK
#define BAD XIAOTAI_ERR_INVALID_RESPONSE
#define INVALID XIAOTAI_ERR_INVALID_STATE
#define NONE XIAOTAI_CLOUD_SERVICE_NOT_SENT
#define UNKNOWN XIAOTAI_CLOUD_SERVICE_UNKNOWN
#define BROKER XIAOTAI_CLOUD_SERVICE_BROKER_CONFIRMED
#define PENDING XIAOTAI_CLOUD_SERVICE_SAVE_PENDING
#define SAVED XIAOTAI_CLOUD_SERVICE_SAVED

struct xiaotai_mqtt { xiaotai_mqtt_handler_t handler; void *ctx; };
static xiaotai_mqtt_t fake;
static unsigned creates, destroys, publishes;
static bool retry_stop;
static bool already, delayed, no_ack, drop, bad_sub, wrong, no_memory;
static const char *next_grant;
static const char *valid="{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"abc\",\"device_key\":\"secret\"}}";
static const char *conflict="{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"abc\",\"device_key\":\"Secret\"}}";
static void emit(xiaotai_mqtt_event_t e) { assert(fake.handler); fake.handler(fake.ctx,&e); }
static void data(const char *body)
{
    static const char topic[]="device/tmp-device/cmd";
    size_t n=strlen(body);
    for (size_t offset=0;offset<n;) {
        size_t len=n-offset>24?24:n-offset;
        emit((xiaotai_mqtt_event_t){.kind=XIAOTAI_MQTT_DATA,.topic=topic,.topic_size=sizeof(topic)-1,
            .total=n,.offset=offset,.size=len,.data=(const uint8_t *)body+offset});
        offset+=len;
    }
}
xiaotai_err_t xiaotai_api_http_transport(void *ctx,const xiaotai_api_request_t *r,xiaotai_api_reply_t *out)
{
    (void)ctx;
    const char *text;
    if (!strcmp(r->url,"https://demo.test/services")) text=
        "{\"ai-srv\":\"https://demo.test\",\"call-srv\":\"https://demo.test\","
        "\"device-srv\":\"https://demo.test\",\"mqtt-srv\":\"mqtts://demo.test:8883\","
        "\"tirtc-srv\":\"https://demo.test\",\"voip-srv\":\"https://demo.test\"}";
    else {
        assert(!strcmp(r->url,"https://demo.test/v1/device/report"));
        text=already?"{\"code\":40901,\"data\":{\"code\":\"wrong\"}}":
            "{\"code\":200,\"data\":{\"code\":\"123456\",\"temp_token\":\"temp\","
            "\"temp_client_id\":\"tmp-device\"}}";
    }
    assert(strlen(text)<out->capacity && r->timeout_ms>0);
    memcpy(out->body,text,strlen(text));
    out->size=strlen(text);
    out->status=200;
    return OK;
}
xiaotai_err_t xiaotai_mqtt_create_with_options(const xiaotai_mqtt_config_t *cfg,
    const xiaotai_mqtt_create_options_t *options,xiaotai_mqtt_t **out)
{
    assert(creates==destroys && options->struct_size==sizeof(*options));
    assert(options->reconnect==XIAOTAI_MQTT_RECONNECT_DISABLED);
    assert(!strcmp(cfg->client_id,"tmp-device") && !strcmp(cfg->username,cfg->client_id));
    assert(!strcmp(cfg->password,"temp"));
    assert(!strcmp(cfg->uri,"mqtts://demo.test:8883"));
    assert(cfg->ctx == control);
    ++creates;
    fake=(xiaotai_mqtt_t){cfg->handler,cfg->ctx};
    *out=&fake;
    return OK;
}
xiaotai_err_t xiaotai_mqtt_create(const xiaotai_mqtt_config_t *cfg,xiaotai_mqtt_t **out)
{ (void)cfg; (void)out; assert(0); return XIAOTAI_FAIL; }
xiaotai_err_t xiaotai_mqtt_start(xiaotai_mqtt_t *c)
{
    assert(c==&fake);
    emit((xiaotai_mqtt_event_t){.kind=XIAOTAI_MQTT_CONNECTED});
    return OK;
}
xiaotai_err_t xiaotai_mqtt_subscribe(xiaotai_mqtt_t *c,const xiaotai_mqtt_topic_t *topics,
                                     size_t count,int32_t *mid)
{
    assert(c==&fake && count==1 && topics[0].qos==1 && !strcmp(topics[0].topic,"device/tmp-device/cmd"));
    uint8_t code=bad_sub?0:1;
    xiaotai_mqtt_event_t e={.kind=XIAOTAI_MQTT_SUBSCRIBED,.message_id=88,.granted=&code,.granted_count=1};
    emit(e);
    if (!wrong) { e.message_id=22; emit(e); }
    *mid=22;
    if (next_grant) data(next_grant);
    return OK;
}
xiaotai_err_t xiaotai_mqtt_publish(xiaotai_mqtt_t *c,const char *topic,const void *p,size_t n,
                                    uint8_t qos,xiaotai_mqtt_send_t send,int32_t *mid)
{
    assert(c==&fake && qos==1 && send==XIAOTAI_MQTT_SEND_NOW);
    assert(!strcmp(topic,"device/tmp-device/ack") && n==12 && !memcmp(p,"{\"ack\":true}",12));
    if (no_memory) { *mid=0; return XIAOTAI_ERR_NO_MEM; }
    ++publishes;
    *mid=23;
    emit((xiaotai_mqtt_event_t){.kind=XIAOTAI_MQTT_PUBLISHED,.message_id=24});
    if (drop) emit((xiaotai_mqtt_event_t){.kind=XIAOTAI_MQTT_DISCONNECTED});
    if (!no_ack) emit((xiaotai_mqtt_event_t){.kind=XIAOTAI_MQTT_PUBLISHED,.message_id=23});
    return OK;
}
xiaotai_err_t xiaotai_mqtt_wake(xiaotai_mqtt_t *c)
{
    assert(c==&fake);
    emit((xiaotai_mqtt_event_t){.kind=XIAOTAI_MQTT_WAKE});
    return OK;
}
xiaotai_err_t xiaotai_mqtt_request_stop(xiaotai_mqtt_t *c,xiaotai_mqtt_stop_ticket_t *out)
{
    assert(c==&fake && creates!=destroys);
    *out=creates;
    return OK;
}
xiaotai_err_t xiaotai_mqtt_wait_stopped(xiaotai_mqtt_t *c,xiaotai_mqtt_stop_ticket_t id,uint32_t ms)
{
    (void)ms;
    assert(c==&fake && id==creates);
    if (retry_stop) { retry_stop = false; return XIAOTAI_FAIL; }
    return delayed?XIAOTAI_ERR_TIMEOUT:OK;
}
xiaotai_err_t xiaotai_mqtt_destroy(xiaotai_mqtt_t *c)
{
    assert(c==&fake && creates==destroys+1 && !delayed);
    memset(&fake,0,sizeof(fake));
    ++destroys;
    return OK;
}

static Session *start(void)
{
    Session *s=NULL;
    xiaotai_cloud_service_session_options options={.builtin_url="https://demo.test/services",
        .bind_budget_ms=4000,.cleanup_margin_ms=100,.http_ms=1000};
    fail_payload = true;
    assert(xt_service_session_create(&options, &s) == XIAOTAI_ERR_NO_MEM && !s && !fail_payload);
    assert(!xt_service_session_create(&options,&s) && s);
    assert(s == control);
    return s;
}
static void report(Session *s)
{
    xiaotai_cloud_service_report_fields fields={.fingerprint="02:00:00:00:00:01"};
    assert(!xt_service_bind_report(s,&fields,1000));
    already=true;
    assert(xt_service_bind_report(s,&fields,1000)==XIAOTAI_ERR_BUSY);
    already=false;
    char code[17]="stale";
    xiaotai_cloud_service_expiry ttl={.known=true,.remaining_ms=2};
    assert(xt_service_bind_code(s,code,4,&ttl)==XIAOTAI_ERR_INVALID_SIZE && !code[0]);
    assert(!xt_service_bind_code(s,code,sizeof(code),&ttl));
    assert(!strcmp(code,"123456") && !ttl.known && !ttl.remaining_ms);
}
static Ref grant(Session *s)
{
    report(s);
    Reason reason;
    Ref ref;
    assert(!xt_service_bind_open(s,500,&reason) && !reason);
    data("{\"type\":\"unrelated\"}");
    data(valid);
    data(valid);
    assert(!xt_service_bind_receive(s,500,&ref,&reason) && !reason);
    return ref;
}

int main(void)
{
    const char *system="system";
    assert(!xiaotai_clock_init(&(xiaotai_clock_config_t){.servers=&system,.server_count=1,.trust_kept_time=true}));
    Session *s=start();
    Reason reason;
    Delivery delivery;
    Identity id;
    Ref ref;
    report(s);
    for (int i = 0; i < 3; ++i) {
        fail_payload = true;
        assert(xt_service_bind_open(s, 500, &reason) == XIAOTAI_ERR_BUSY && !fail_payload);
    }
    bad_sub=true;
    assert(xt_service_bind_open(s,500,&reason)==BAD);
    assert(reason==XIAOTAI_CLOUD_SERVICE_BIND_SUBSCRIPTION_REJECTED);
    assert(!xt_service_bind_close(s));
    bad_sub=false;
    report(s);
    wrong=true;
    assert(xt_service_bind_open(s,35,&reason)==XIAOTAI_ERR_TIMEOUT);
    assert(!xt_service_bind_close(s));
    wrong=false;

    for (int i=0;i<3;++i) {
        report(s);
        assert(!xt_service_bind_open(s,500,&reason));
        data(i==0?"{\"type\":\"auth_grant\",\"payload\":{}}":
             i==1?"{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"a\",\"device_id\":\"a\",\"device_key\":\"k\"}}":
                  "{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"a\\u0000b\",\"device_key\":\"k\"}}");
        assert(xt_service_bind_receive(s,500,&ref,&reason)==BAD);
        assert(reason==XIAOTAI_CLOUD_SERVICE_BIND_MALFORMED_GRANT);
        assert(!xt_service_bind_close(s));
    }
    ref=grant(s);
    data(conflict);
    assert(xt_service_bind_confirm(s,ref,500,&delivery,&reason)==BAD);
    assert(reason==XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH && delivery==NONE && !publishes);
    assert(!xt_service_bind_close(s));
    assert(xt_service_bind_read_identity(s,ref,&id)==INVALID && !id.device_key[0]);

    ref=grant(s);
    assert(!xt_service_bind_read_identity(s,ref,&id));
    assert(!strcmp(id.device_key,"secret") && !strcmp(id.device_id,"abc"));
    no_memory=true;
    assert(xt_service_bind_confirm(s,ref,500,&delivery,&reason)==XIAOTAI_ERR_NO_MEM);
    assert(delivery==NONE && !publishes);
    no_memory=false;
    assert(!xt_service_bind_close(s));

    ref=grant(s);
    drop=true;
    delayed=true;
    assert(xt_service_bind_confirm(s,ref,500,&delivery,&reason)==XIAOTAI_FAIL);
    assert(delivery==UNKNOWN && publishes==1);
    assert(xt_service_bind_retry(s,ref,&id,SAVED,500,&delivery,&reason)==XIAOTAI_ERR_BUSY);
    assert(delivery==NONE && publishes==1);
    delayed=false;
    drop=false;
    next_grant=valid;
    assert(!xt_service_bind_retry(s,ref,&id,PENDING,500,&delivery,&reason));
    assert(delivery==NONE && publishes==1);
    assert(!xt_service_bind_confirm(s,ref,500,&delivery,&reason));
    assert(delivery==BROKER && publishes==2);
    assert(xt_service_bind_retry(s,ref,&id,SAVED,500,&delivery,&reason)==INVALID);
    assert(delivery==NONE && publishes==2);
    assert(!xt_service_bind_close(s));

    next_grant=NULL;
    ref=grant(s);
    no_ack=true;
    assert(xt_service_bind_confirm(s,ref,35,&delivery,&reason)==XIAOTAI_ERR_TIMEOUT);
    assert(delivery==UNKNOWN && publishes==3);
    next_grant=valid;
    no_ack=false;
    assert(!xt_service_bind_retry(s,ref,&id,SAVED,500,&delivery,&reason));
    assert(delivery==BROKER && publishes==4);
    xt_service_identity_clear(&id);
    assert(!id.device_key[0] && !id.device_id[0]);
    delayed=true;
    assert(xt_service_session_destroy(&s)==XIAOTAI_ERR_BUSY && s);
    data(conflict);
    delayed=false;
    retry_stop=true;
    assert(xt_service_session_destroy(&s)==XIAOTAI_ERR_BUSY && s);
    assert(!retry_stop);
    assert(!xt_service_session_destroy(&s) && !s && creates==destroys);
    puts("binding: strict SUBACK, fragments, identity conflict, silent cleanup, ACK ordering and retry passed");
    return 0;
}
