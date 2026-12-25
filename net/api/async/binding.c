// SPDX-License-Identifier: MIT
/* Temporary MQTT sessions are isolated from the permanent notification
 * channel. A serial worker owns all decisions. Each client has one producer,
 * one consumer and a fixed mailbox that outlives every admitted callback. */
#include "xiaotai/port/mem.h"
#include "service_internal.h"
#include "xiaotai/json.h"
#include "xiaotai/port/mqtt.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { FRAGMENT_BYTES=4096, GRANT_BYTES=16384, SLOTS=32, MAX_TEMPORARY=2 };
typedef struct {
    int64_t time;
    uint32_t operation, sequence;
    int32_t mid;
    xiaotai_mqtt_event_kind_t kind;
    bool malformed, retained;
    size_t total, offset, size, topic_size;
    uint8_t data[FRAGMENT_BYTES];
    char topic[XIAOTAI_MQTT_TOPIC_MAX];
} Arrival;

typedef struct {
    Arrival inbox[SLOTS];
    char text[GRANT_BYTES];
} BindPayload;

struct XtTemporary {
    xiaotai_mqtt_t *client;
    xiaotai_mqtt_stop_ticket_t stop;
    xiaotai_signal_t ready;
    atomic_uint written, consumed, operation;
    atomic_bool sealed, gap;
    BindPayload *payload;
    char cmd[96], ack[96];
    size_t total, used;
    int32_t fragment_mid, sub, pub;
    bool started, subscribed, matched, submitted, failed;
};
static atomic_uint occupied;

static void callback(void *ctx,const xiaotai_mqtt_event_t *event)
{
    XtTemporary *c=ctx;
    if (atomic_load(&c->sealed)) return;
    unsigned pos=atomic_load(&c->written);
    if (pos-atomic_load(&c->consumed)>=SLOTS) {
        atomic_store(&c->gap,true);
        xiaotai_signal_give(&c->ready);
        return;
    }
    Arrival *a=&c->payload->inbox[pos%SLOTS];
    a->time=xiaotai_time_us();
    a->sequence=pos;
    a->operation=atomic_load(&c->operation);
    a->mid=event->message_id;
    a->kind=event->kind;
    if (a->kind==XIAOTAI_MQTT_SUBSCRIBED) {
        a->malformed=event->granted_count!=1 || !event->granted || event->granted[0]!=1;
    } else if (a->kind==XIAOTAI_MQTT_DATA) {
        a->retained=event->retained;
        a->total=event->total;
        a->offset=event->offset;
        a->size=event->size;
        a->topic_size=event->topic_size;
        a->malformed=!event->topic || a->topic_size>sizeof(a->topic) ||
                     a->size>sizeof(a->data) || (!event->data && a->size);
        if (!a->malformed) {
            memcpy(a->topic,event->topic,a->topic_size);
            if (a->size) memcpy(a->data,event->data,a->size);
        }
    }
    atomic_store(&c->written,pos+1);
    xiaotai_signal_give(&c->ready);
}

static XtTemporary *reserve(void)
{
    unsigned used=atomic_load(&occupied);
    do {
        if (used>=MAX_TEMPORARY) return NULL;
    } while (!atomic_compare_exchange_weak(&occupied,&used,used+1));
    XtTemporary *c=xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL,1,sizeof(*c));
    if (c) c->payload=xiaotai_mem_calloc(XIAOTAI_MEM_BULK,1,sizeof(*c->payload));
    if (!c || !c->payload || xiaotai_signal_init(&c->ready)) {
        if (c) xiaotai_mem_free(c->payload);
        xiaotai_mem_free(c);
        atomic_fetch_sub(&occupied,1);
        return NULL;
    }
    atomic_init(&c->written,0);
    atomic_init(&c->consumed,0);
    atomic_init(&c->operation,0);
    atomic_init(&c->sealed,false);
    atomic_init(&c->gap,false);
    return c;
}
static int reap(XtBinding *b)
{
    XtTemporary *c=b->client;
    if (!c) return XIAOTAI_OK;
    if (!atomic_load(&c->sealed) || c->failed) return XIAOTAI_ERR_BUSY;
    if (c->started) {
        if (!c->stop) {
            int rc=xiaotai_mqtt_request_stop(c->client,&c->stop);
            if (rc) {
                if (rc!=XIAOTAI_ERR_NO_MEM) c->failed=true;
                return XIAOTAI_ERR_BUSY;
            }
        }
        int rc=xiaotai_mqtt_wait_stopped(c->client,c->stop,0);
        if (rc) {
            /* Keep the client and its callback context alive. Only the
             * backend may authorize retry after an isolated cleanup. */
            if (rc==XIAOTAI_FAIL) c->stop=0;
            else if (rc!=XIAOTAI_ERR_TIMEOUT) c->failed=true;
            return XIAOTAI_ERR_BUSY;
        }
        c->started=false;
    }
    if (c->client && xiaotai_mqtt_destroy(c->client)) return XIAOTAI_ERR_BUSY;
    xiaotai_signal_deinit(&c->ready);
    xt_service_wipe(c->payload,sizeof(*c->payload));
    xiaotai_mem_free(c->payload);
    xt_service_wipe(c,sizeof(*c));
    xiaotai_mem_free(c);
    b->client=NULL;
    atomic_fetch_sub(&occupied,1);
    return XIAOTAI_OK;
}
int xt_binding_retire(XtService *s,bool invalidate)
{
    XtBinding *b=&s->binding;
    if (b->client) atomic_store(&b->client->sealed,true);
    if (invalidate) {
        XtTemporary *pending=b->client;
        xt_service_wipe(b,sizeof(*b));
        b->client=pending;
    }
    return reap(b);
}
int xt_service_bind_close(XtService *s)
{
    int rc=xt_service_begin(s,true);
    if (rc) return rc;
    return xt_service_end(s,xt_binding_retire(s,true));
}

static int fault(XtBinding *b,XtReason reason)
{
    b->fault=reason;
    return XIAOTAI_ERR_INVALID_RESPONSE;
}

static bool unique(const xiaotai_json_doc_t *doc,int object,const char *key)
{
    bool seen=false;
    for (size_t i=0;i<doc->count;++i) {
        if (doc->tokens[i].parent!=object || !xiaotai_json_equals(doc,(int)i,key)) continue;
        if (seen) return false;
        seen=true;
    }
    return true;
}

/* Keep the parse tree on the worker stack. It contains byte offsets only.
 * The first well-formed identity becomes the comparison baseline immediately. */
static int parse(XtBinding *b,const char *data,size_t size)
{
    xiaotai_json_token_t tokens[XIAOTAI_API_REPLY_TOKENS];
    xiaotai_json_doc_t doc;
    size_t count=0;
    if (memchr(data,0,size) ||
        xiaotai_json_parse(data,size,tokens,XIAOTAI_API_REPLY_TOKENS,&count,&doc) ||
        !count || tokens[0].type!=XIAOTAI_JSON_OBJECT || !unique(&doc,0,"type"))
        return fault(b,XIAOTAI_CLOUD_SERVICE_BIND_MALFORMED_GRANT);
    if (!xiaotai_json_equals(&doc,xiaotai_json_get(&doc,0,"type"),"auth_grant")) return XIAOTAI_OK;
    int p=xiaotai_json_get(&doc,0,"payload");
    if (!unique(&doc,0,"payload") || (p>=0 && (!unique(&doc,p,"device_id") || !unique(&doc,p,"device_key"))))
        return fault(b,XIAOTAI_CLOUD_SERVICE_BIND_MALFORMED_GRANT);
    XtIdentity input={0},id={0};
    xiaotai_api_grant_t kind=xiaotai_api_grant_parse("auth_grant",data,size,
        input.device_id,sizeof(input.device_id),input.device_key,sizeof(input.device_key));
    /* KEEP is meaningful only on a signed report of an existing identity. */
    if (kind==XIAOTAI_API_GRANT_KEEP && b->expected.device_id[0]) {
        input=b->expected;
        kind=XIAOTAI_API_GRANT_IDENTITY;
    }
    int rc=XIAOTAI_OK;
    if (kind!=XIAOTAI_API_GRANT_IDENTITY || xt_identity_copy(&id,&input)) {
        rc=fault(b,XIAOTAI_CLOUD_SERVICE_BIND_MALFORMED_GRANT);
    } else {
        bool same_expected=xt_identity_equal(&id,&b->expected);
        bool same_granted=xt_identity_equal(&id,&b->granted);
        if ((b->expected.device_id[0] && !same_expected) || (b->granted.device_id[0] && !same_granted))
            rc=fault(b,XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH);
        else {
            b->granted=id;
            b->client->matched=true;
        }
    }
    xt_service_identity_clear(&input);
    xt_service_identity_clear(&id);
    return rc;
}

static int fragment(XtBinding *b,const Arrival *e)
{
    XtTemporary *c=b->client;
    if (!c->subscribed) return XIAOTAI_OK;
    if (e->malformed || e->retained || !e->total || e->total>sizeof(c->payload->text) ||
        e->topic_size!=strlen(c->cmd) || memcmp(c->cmd,e->topic,e->topic_size) ||
        !e->size || e->offset!=c->used || e->offset>e->total || e->size>e->total-e->offset ||
        (c->used && (e->total!=c->total || e->mid!=c->fragment_mid)))
        return fault(b,XIAOTAI_CLOUD_SERVICE_BIND_MALFORMED_GRANT);
    if (!c->used) { c->total=e->total; c->fragment_mid=e->mid; }
    memcpy(c->payload->text+c->used,e->data,e->size);
    c->used+=e->size;
    if (c->used!=c->total) return XIAOTAI_OK;
    int rc=parse(b,c->payload->text,c->used);
    xt_service_wipe(c->payload->text,c->used);
    c->used=c->total=0;
    return rc;
}

typedef enum { OPEN=1, GRANT, CHECK, ACK } Step;
static int64_t deadline(const XtBinding *b,uint32_t ms)
{
    int64_t end=xiaotai_time_us()+(int64_t)ms*1000;
    return end<b->expires?end:b->expires;
}
static int handle(XtBinding *b,Step step,const Arrival *e,bool *done)
{
    XtTemporary *c=b->client;
    switch (e->kind) {
    case XIAOTAI_MQTT_CONNECTED: {
        if (c->sub || step!=OPEN) return XIAOTAI_FAIL;
        const xiaotai_mqtt_topic_t topic={c->cmd,1};
        int rc=xiaotai_mqtt_subscribe(c->client,&topic,1,&c->sub);
        if (rc) return rc;
        if (c->sub<=0) return XIAOTAI_FAIL;
        break;
    }
    case XIAOTAI_MQTT_SUBSCRIBED:
        if (step!=OPEN || e->operation!=OPEN || c->sub<=0 || c->sub!=e->mid) break;
        if (e->malformed) return fault(b,XIAOTAI_CLOUD_SERVICE_BIND_SUBSCRIPTION_REJECTED);
        c->subscribed=true;
        *done=true;
        break;
    case XIAOTAI_MQTT_DATA: {
        int rc=fragment(b,e);
        if (rc) return rc;
        if (step==GRANT && c->matched) *done=true;
        break;
    }
    case XIAOTAI_MQTT_PUBLISHED:
        if (step==ACK && e->operation==ACK && c->pub>0 && e->mid==c->pub) *done=true;
        break;
    case XIAOTAI_MQTT_DISCONNECTED: case XIAOTAI_MQTT_ERROR:
        return XIAOTAI_FAIL;
    case XIAOTAI_MQTT_WAKE: break;
    }
    return XIAOTAI_OK;
}

/* An arrival may beat the native call's return. The owner never reads the
 * pending packet number. Match a copied event only after the call completed.
 * No waiter may extend its budget due to an unrelated message. */
static int pump(XtService *s,Step step,int64_t until)
{
    XtBinding *b=&s->binding;
    XtTemporary *c=b->client;
    if (!c || atomic_load(&c->sealed)) return XIAOTAI_ERR_INVALID_STATE;
    for (;;) {
        if (xt_service_cancelled(s)) return XIAOTAI_ERR_INVALID_STATE;
        if (atomic_load(&c->gap)) return XIAOTAI_FAIL;
        int64_t left=until-xiaotai_time_us();
        if (left<=0) return XIAOTAI_ERR_TIMEOUT;
        unsigned index=atomic_load(&c->consumed);
        if (index!=atomic_load(&c->written)) {
            Arrival *e=&c->payload->inbox[index%SLOTS];
            bool done=false;
            int rc=e->sequence!=index?XIAOTAI_FAIL:
                e->time>=until?XIAOTAI_ERR_TIMEOUT:handle(b,step,e,&done);
            xt_service_wipe(e,sizeof(*e));
            atomic_store(&c->consumed,index+1);
            if (rc || done) return rc;
            continue;
        }
        if (step==CHECK) return XIAOTAI_OK;
        uint32_t wait=left>50000?50:(uint32_t)((left+999)/1000);
        if (!xiaotai_signal_take(&c->ready,wait) && xiaotai_time_us()<until &&
            xiaotai_mqtt_wake(c->client)) return XIAOTAI_FAIL;
    }
}

static int finish(XtService *s,XtReason *why,int rc)
{
    XtBinding *b=&s->binding;
    if (b->fault) {
        *why=b->fault;
        rc=XIAOTAI_ERR_INVALID_RESPONSE;
    }
    if (rc && rc!=XIAOTAI_ERR_BUSY) (void)xt_binding_retire(s,false);
    return xt_service_end(s,rc);
}

static int open_instance(XtService *s,int64_t until)
{
    XtBinding *b=&s->binding;
    if (reap(b)) return XIAOTAI_ERR_BUSY;
    if (!b->report.code[0] || xiaotai_time_us()>=b->expires) return XIAOTAI_ERR_INVALID_STATE;
    XtTemporary *c=reserve();
    if (!c) return XIAOTAI_ERR_BUSY;
    b->client=c;
    const char *id=b->report.temp_client_id;
    snprintf(c->cmd,sizeof(c->cmd),"device/%s/cmd",id);
    snprintf(c->ack,sizeof(c->ack),"device/%s/ack",id);
    xiaotai_mqtt_config_t cfg={.uri=s->endpoints.mqtt,.client_id=id,.username=id,
        .password=b->report.temp_token,.keepalive_s=60,.rx_buffer_bytes=FRAGMENT_BYTES,
        .tx_buffer_bytes=1024,.outbox_limit_bytes=1024,.handler=callback,.ctx=c};
    const xiaotai_mqtt_create_options_t opts={
        .struct_size=sizeof(opts),.reconnect=XIAOTAI_MQTT_RECONNECT_DISABLED
    };
    int rc=xiaotai_mqtt_create_with_options(&cfg,&opts,&c->client);
    if (rc==XIAOTAI_ERR_NOT_SUPPORTED) {
        uint64_t delay=(uint64_t)s->options.bind_budget_ms+s->options.cleanup_margin_ms;
        if (delay>INT_MAX) return XIAOTAI_ERR_NOT_SUPPORTED;
        cfg.reconnect_ms=(uint32_t)delay;
        rc=xiaotai_mqtt_create(&cfg,&c->client);
    }
    if (rc) return rc;
    atomic_store(&c->operation,OPEN);
    rc=xiaotai_mqtt_start(c->client);
    if (rc) return rc;
    c->started=true;
    b->consumed=true;
    rc=pump(s,OPEN,until);
    if (!rc) atomic_store(&c->operation,GRANT);
    return rc;
}

int xt_service_bind_open(XtService *s,uint32_t ms,XtReason *why)
{
    if (why) *why=XIAOTAI_CLOUD_SERVICE_BIND_REASON_NONE;
    if (!ms || !why) return XIAOTAI_ERR_INVALID_ARG;
    int rc=xt_service_begin(s,false);
    if (rc) return rc;
    XtBinding *b=&s->binding;
    if (b->fault) return finish(s,why,XIAOTAI_ERR_INVALID_RESPONSE);
    if (b->consumed) return xt_service_end(s,XIAOTAI_ERR_INVALID_STATE);
    return finish(s,why,open_instance(s,deadline(b,ms)));
}
int xt_service_bind_receive(XtService *s,uint32_t ms,XtGrant *out,XtReason *why)
{
    if (out) *out=(XtGrant){0};
    if (why) *why=XIAOTAI_CLOUD_SERVICE_BIND_REASON_NONE;
    if (!ms || !out || !why) return XIAOTAI_ERR_INVALID_ARG;
    int rc=xt_service_begin(s,false);
    if (rc) return rc;
    XtBinding *b=&s->binding;
    if (b->fault) return finish(s,why,XIAOTAI_ERR_INVALID_RESPONSE);
    if (b->delivered || !b->client || !b->client->subscribed)
        return xt_service_end(s,XIAOTAI_ERR_INVALID_STATE);
    int64_t end=deadline(b,ms);
    rc=pump(s,GRANT,end);
    if (!rc) rc=pump(s,CHECK,end);
    if (!rc && s->counter==UINT64_MAX) rc=XIAOTAI_ERR_NO_MEM;
    if (!rc) {
        b->ref=(XtGrant){.opaque={s->tag,++s->counter}};
        b->delivered=true;
        *out=b->ref;
    }
    return finish(s,why,rc);
}
static bool valid(const XtBinding *b,XtGrant ref)
{
    return b->delivered && b->ref.opaque[0]==ref.opaque[0] && b->ref.opaque[1]==ref.opaque[1];
}
int xt_service_bind_read_identity(XtService *s,XtGrant ref,XtIdentity *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    xt_service_identity_clear(out);
    int rc=xt_service_begin(s,false);
    if (rc) return rc;
    if (!valid(&s->binding,ref) || s->binding.fault) rc=XIAOTAI_ERR_INVALID_STATE;
    else *out=s->binding.granted;
    return xt_service_end(s,rc);
}

int xt_binding_poll(XtService *s,XtReason *why)
{
    *why=XIAOTAI_CLOUD_SERVICE_BIND_REASON_NONE;
    int rc=xt_service_begin(s,false);
    if (rc) return rc;
    rc=pump(s,CHECK,s->binding.expires);
    return finish(s,why,rc);
}

static int confirm(XtService *s,int64_t end,XtDelivery *delivery)
{
    XtBinding *b=&s->binding;
    XtTemporary *c=b->client;
    if (b->confirmed || !c || !c->matched || c->submitted) return XIAOTAI_ERR_INVALID_STATE;
    int rc=pump(s,CHECK,end);
    if (rc) return rc;
    static const char ack[]="{\"ack\":true}";
    c->submitted=true;
    atomic_store(&c->operation,ACK);
    rc=xiaotai_mqtt_publish(c->client,c->ack,ack,sizeof(ack)-1,1,XIAOTAI_MQTT_SEND_NOW,&c->pub);
    if (rc==XIAOTAI_ERR_NO_MEM || rc==XIAOTAI_ERR_INVALID_ARG) return rc;
    if (rc==XIAOTAI_ERR_INVALID_STATE) return XIAOTAI_FAIL;
    *delivery=XIAOTAI_CLOUD_SERVICE_UNKNOWN;
    if (rc || c->pub<=0) return XIAOTAI_FAIL;
    rc=pump(s,ACK,end);
    if (!rc) {
        *delivery=XIAOTAI_CLOUD_SERVICE_BROKER_CONFIRMED;
        b->confirmed=true;
    }
    return rc;
}

int xt_service_bind_confirm(XtService *s,XtGrant ref,uint32_t ms,
                                       XtDelivery *delivery,XtReason *why)
{
    if (delivery) *delivery=XIAOTAI_CLOUD_SERVICE_NOT_SENT;
    if (why) *why=XIAOTAI_CLOUD_SERVICE_BIND_REASON_NONE;
    if (!ms || !delivery || !why) return XIAOTAI_ERR_INVALID_ARG;
    int rc=xt_service_begin(s,false);
    if (rc) return rc;
    if (!valid(&s->binding,ref) || s->binding.confirmed)
        return xt_service_end(s,XIAOTAI_ERR_INVALID_STATE);
    if (!s->binding.fault) rc=confirm(s,deadline(&s->binding,ms),delivery);
    return finish(s,why,rc);
}

int xt_service_bind_retry(XtService *s,XtGrant ref,const XtIdentity *expected,
                                     xiaotai_cloud_service_save_state saved,uint32_t ms,
                                     XtDelivery *delivery,XtReason *why)
{
    if (delivery) *delivery=XIAOTAI_CLOUD_SERVICE_NOT_SENT;
    if (why) *why=XIAOTAI_CLOUD_SERVICE_BIND_REASON_NONE;
    if (!ms || !expected || !delivery || !why ||
        (saved!=XIAOTAI_CLOUD_SERVICE_SAVE_PENDING && saved!=XIAOTAI_CLOUD_SERVICE_SAVED))
        return XIAOTAI_ERR_INVALID_ARG;
    int rc=xt_service_begin(s,false);
    if (rc) return rc;
    XtBinding *b=&s->binding;
    if (!valid(b,ref) || b->confirmed) return xt_service_end(s,XIAOTAI_ERR_INVALID_STATE);
    if (b->fault) return finish(s,why,XIAOTAI_ERR_INVALID_RESPONSE);
    XtIdentity id;
    rc=xt_identity_copy(&id,expected);
    if (rc) return xt_service_end(s,rc);
    bool same=xt_identity_equal(&id,&b->granted);
    xt_service_identity_clear(&id);
    if (!same) return finish(s,why,fault(b,XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH));
    int64_t end=deadline(b,ms);
    rc=open_instance(s,end);
    if (!rc) rc=pump(s,GRANT,end);
    if (!rc) rc=pump(s,CHECK,end);
    if (!rc && saved==XIAOTAI_CLOUD_SERVICE_SAVED) rc=confirm(s,end,delivery);
    return finish(s,why,rc);
}
