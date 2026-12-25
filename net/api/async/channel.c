// SPDX-License-Identifier: MIT
/* Permanent station only. The worker renews subscriptions after each
 * reconnect and emits heartbeats only after subscription acceptance. */
#include "channel.h"
#include "service_internal.h"
#include "access_store.h"
#include "xiaotai/port/mqtt.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/worker.h"
#include <stdatomic.h>
#include <string.h>
#include <errno.h>
#include <stdio.h>

typedef enum { CONNECT, SUBACK, DATA, DISCONNECT, FAULT } Kind;
typedef struct {
    Kind kind;
    int mid;
    unsigned count;
    bool command, refused;
    char text[16384];
    size_t used,total;
} Message;
static atomic_flag occupied=ATOMIC_FLAG_INIT;
static struct {
    uint32_t epoch;
    uint64_t session;
    atomic_int state;
    xiaotai_mqtt_stop_ticket_t stop;
    bool started,isolated;
    xiaotai_mqtt_t *mq;
    xiaotai_queue_t inbox;
    xt_worker_t *worker;
    atomic_bool quit;
    Message fragment;
    char cmd[128], notify[128], ack[128], up[128];
} c;
static bool enqueue(const Message *m)
{
    if (xiaotai_queue_send(&c.inbox,m,0)) return true;
    xt_cloud_gap(c.epoch);
    return false;
}
static bool topic(const xiaotai_mqtt_event_t *e,const char *expected)
{
    return e->topic && strlen(expected)==e->topic_size && !memcmp(e->topic,expected,e->topic_size);
}
static void callback(void *arg,const xiaotai_mqtt_event_t *e)
{
    (void)arg;
    if (atomic_load(&c.quit)) return;
    Message m={.mid=e->message_id};
    switch (e->kind) {
    case XIAOTAI_MQTT_CONNECTED: m.kind=CONNECT; break;
    case XIAOTAI_MQTT_DISCONNECTED: m.kind=DISCONNECT; c.fragment.used=0; break;
    case XIAOTAI_MQTT_ERROR:
        if (e->error==XIAOTAI_MQTT_ERROR_TRANSPORT) return;
        m.kind=FAULT;
        break;
    case XIAOTAI_MQTT_SUBSCRIBED:
        m.kind=SUBACK;
        m.count=e->granted_count;
        for (size_t i=0;i<e->granted_count;++i)
            if (!e->granted || e->granted[i]>1) m.refused=true;
        break;
    case XIAOTAI_MQTT_DATA: {
        if (e->retained || !e->total || e->total>sizeof(m.text)) return;
        Message *p=&c.fragment;
        bool command=topic(e,c.cmd);
        if (!command && !topic(e,c.notify)) return;
        if (!e->offset) {
            p->used=0;
            p->total=e->total;
            p->kind=DATA;
            p->command=command;
            p->mid=e->message_id;
        }
        if (p->used!=e->offset || p->total!=e->total || p->command!=command || p->mid!=e->message_id ||
            p->used>e->total || e->size>e->total-p->used || (!e->data && e->size)) {
            p->used=0;
            xt_cloud_gap(c.epoch);
            return;
        }
        if (e->size) memcpy(p->text+p->used,e->data,e->size);
        p->used+=e->size;
        if (p->used==e->total) { enqueue(p); p->used=0; }
        return;
    }
    default: return;
    }
    enqueue(&m);
}
static int64_t millis(void) { return xiaotai_time_us()/1000; }
static int send_ack(int32_t *mid)
{
    static const char body[]="{\"ack\":true}";
    return xiaotai_mqtt_publish(c.mq,c.ack,body,sizeof(body)-1,1,XIAOTAI_MQTT_SEND_QUEUED,mid);
}
static void signal(XtCloudOp type,uint32_t serial)
{
    XtCloudEvent event={.type=type,.epoch=c.epoch,.serial=serial};
    xt_cloud_deliver(&event);
}
static void dispatch(void *arg)
{
    (void)arg;
    bool ready=false;
    int32_t sub=-1;
    uint32_t seq=0;
    int64_t heartbeat=0,deadline=millis()+15000;
    const xiaotai_mqtt_topic_t topics[]={{c.cmd,1},{c.notify,1}};
    while (!atomic_load(&c.quit)) {
        Message m;
        if (xiaotai_queue_receive(&c.inbox,&m,50)) {
            switch (m.kind) {
            case CONNECT:
                ready=false;
                sub=-1;
                if (xiaotai_mqtt_subscribe(c.mq,topics,2,&sub)) xt_cloud_gap(c.epoch);
                deadline=millis()+10000;
                break;
            case DISCONNECT:
                if (ready) signal(XT_C_OFFLINE,0);
                ready=false;
                sub=-1;
                deadline=millis()+15000;
                break;
            case SUBACK:
                if (m.mid!=sub || sub<=0) break;
                if (m.refused || m.count!=2) {
                    atomic_store(&c.state,-1);
                    xt_cloud_gap(c.epoch);
                    break;
                }
                if (!ready) signal(XT_C_ONLINE,0);
                ready=true;
                atomic_store(&c.state,1);
                deadline=0;
                heartbeat=millis()+30000;
                break;
            case DATA: {
                if (!ready) { xt_cloud_gap(c.epoch); break; }
                XtCloudEvent e;
                XtTransportSecret secret={0};
                int rc=xt_notice_read(m.text,m.used,&e,&secret);
                xt_service_wipe(m.text,m.used);
                if (!rc && e.type==XT_C_INCOMING && e.invite.wx) {
                    rc=xt_access_issue(c.session,c.epoch,XT_W_WECHAT,e.invite.room,
                                       &secret,&e.invite.access);
                    if (rc) xt_cloud_gap(c.epoch);
                }
                xt_secret_clear(&secret);
                if (rc) break;
                if (m.command && send_ack(NULL)) xt_cloud_gap(c.epoch);
                e.epoch=c.epoch;
                xt_cloud_deliver(&e);
                break;
            }
            case FAULT: atomic_store(&c.state,-1); xt_cloud_gap(c.epoch); break;
            }
        }
        int64_t now=millis();
        if (deadline && now>=deadline) {
            xt_cloud_gap(c.epoch);
            deadline=0;
        }
        if (ready && now>=heartbeat) {
            char body[112];
            int n=snprintf(body,sizeof(body),"{\"type\":\"heartbeat\",\"seq\":%u,\"ts\":%lld}",
                           ++seq,(long long)(xiaotai_clock_unix_ms()/1000));
            if (n<=0 || (size_t)n>=sizeof(body) || xiaotai_mqtt_publish(c.mq,c.up,body,(size_t)n,1,
                    XIAOTAI_MQTT_SEND_QUEUED,NULL)) xt_cloud_gap(c.epoch);
            heartbeat=now+30000;
        }
    }
}

static int stop_channel(XtService *s)
{
    if (!s->stop_online) return XIAOTAI_OK;
    atomic_store(&c.quit,true);
    if (c.worker) xt_worker_join(&c.worker);
    if (c.isolated) return XIAOTAI_ERR_BUSY;
    if (c.started) {
        if (!c.stop) {
            int rc=xiaotai_mqtt_request_stop(c.mq,&c.stop);
            if (rc) {
                if (rc!=XIAOTAI_ERR_NO_MEM) c.isolated=true;
                return XIAOTAI_ERR_BUSY;
            }
        }
        int rc=xiaotai_mqtt_wait_stopped(c.mq,c.stop,0);
        if (rc) {
            /* Keep the client and its callback context alive. Only the
             * backend may authorize retry after an isolated cleanup. */
            if (rc==XIAOTAI_FAIL) c.stop=0;
            else if (rc!=XIAOTAI_ERR_TIMEOUT) c.isolated=true;
            return XIAOTAI_ERR_BUSY;
        }
        c.started=false;
    }
    if (c.mq && xiaotai_mqtt_destroy(c.mq)) return XIAOTAI_ERR_BUSY;
    c.mq=NULL;
    xiaotai_queue_deinit(&c.inbox);
    xt_service_wipe(&c.fragment,sizeof(c.fragment));
    s->stop_online=NULL;
    atomic_flag_clear(&occupied);
    return XIAOTAI_OK;
}
int xt_service_online_stop(XtService *s)
{
    int rc=xt_service_begin(s,true);
    if (rc) return rc;
    return xt_service_end(s,stop_channel(s));
}

static int start_channel(XtService *s,uint32_t ms)
{
    if (!s->logged_in || s->stop_online) return XIAOTAI_ERR_INVALID_STATE;
    const char *id=s->device_id;
    if (!*id || strpbrk(id,"/+# \t\r\n") || strlen(id)>64) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_flag_test_and_set(&occupied)) return XIAOTAI_ERR_BUSY;
    int64_t end=millis()+ms;
    char client[72];
    snprintf(client,sizeof(client),"sn_%s",id);
    snprintf(c.cmd,sizeof(c.cmd),"device/%s/cmd",client);
    snprintf(c.notify,sizeof(c.notify),"device/%s/notify",client);
    snprintf(c.ack,sizeof(c.ack),"device/%s/ack",client);
    snprintf(c.up,sizeof(c.up),"device/%s/up",client);
    c.epoch=s->epoch;
    c.session=s->tag;
    c.stop=0;
    atomic_store(&c.quit,false);
    atomic_store(&c.state,0);
    int rc=xiaotai_queue_init(&c.inbox,10,sizeof(Message),XIAOTAI_MEM_BULK);
    if (rc) { atomic_flag_clear(&occupied); return rc; }
    s->stop_online=stop_channel;
    xiaotai_mqtt_config_t cfg={.uri=s->endpoints.mqtt,.client_id=client,.username=id,.password=s->token,
        .keepalive_s=60,.rx_buffer_bytes=4096,.tx_buffer_bytes=4096,.outbox_limit_bytes=8192,.handler=callback};
    rc=xiaotai_mqtt_create(&cfg,&c.mq);
    if (!rc) rc=xiaotai_mqtt_start(c.mq);
    if (!rc) {
        c.started=true;
        if (xt_worker_start(&c.worker,dispatch,NULL,512*1024,XT_WORKER_NORMAL)) rc=XIAOTAI_ERR_NO_MEM;
    }
    if (!rc) {
        while (!atomic_load(&c.state) && millis()<end && !xt_service_cancelled(s))
            xiaotai_delay_ms(5);
        if (atomic_load(&c.state)>0) return XIAOTAI_OK;
        rc=millis()>=end?XIAOTAI_ERR_TIMEOUT:XIAOTAI_FAIL;
    }
    (void)stop_channel(s);
    return rc;
}
int xt_service_online_start(XtService *s,uint32_t ms)
{
    if (!ms) return XIAOTAI_ERR_INVALID_ARG;
    int rc=xt_service_begin(s,true);
    if (rc) return rc;
    return xt_service_end(s,start_channel(s,ms));
}
