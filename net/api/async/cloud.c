// SPDX-License-Identifier: MIT
/* Each authenticated operation runs on one worker. The serial business task
 * submits bounded value objects and never waits on DNS, TLS or a REST reply. */
#include "channel.h"
#include "service_internal.h"
#include "access_store.h"
#include "analysis_internal.h"
#include "fields.h"
#include "xiaotai/api.h"
#include "xiaotai/discovery.h"
#include "xiaotai/port/http.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/worker.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/sys.h"
#include <stdio.h>
#include <stdatomic.h>

enum { GRANT_CLOSED, GRANT_PENDING, GRANT_POLLING, GRANT_HELD };
#define BIND_MS 190000u
#define API_TIMEOUT 6000u
typedef struct {
    uint32_t epoch,serial;
    char room[128],reason[32];
} Decline;

static struct {
    xt_worker_t *worker,*rejector;
    xiaotai_queue_t jobs,results,declines;
    atomic_bool quit;
    atomic_uint epoch,gap;
    uint32_t active;
    XtCloudConfig config;
    XtService *service,*ready;
    bool binding;
    atomic_int gate;
    xiaotai_mutex_t lock;
} cloud;
void xt_cloud_gap(uint32_t epoch)
{
    if (epoch==atomic_load(&cloud.epoch)) atomic_store(&cloud.gap,epoch);
}
void xt_cloud_deliver(const XtCloudEvent *event)
{
    if (event->epoch && event->epoch==atomic_load(&cloud.epoch) && !atomic_load(&cloud.quit) &&
        !xiaotai_queue_send(&cloud.results,event,0)) xt_cloud_gap(event->epoch);
}
bool xt_cloud_next(XtCloudEvent *out)
{
    if (!out || !cloud.worker) return false;
    uint32_t gap=atomic_exchange(&cloud.gap,0);
    if (gap && gap==atomic_load(&cloud.epoch)) {
        memset(out,0,sizeof(*out));
        out->epoch=gap;
        out->type=XT_C_FAULT;
        out->error=-EIO;
        return true;
    }
    return xiaotai_queue_receive(&cloud.results,out,0);
}

/* The expiry is a refresh hint only. Authority comes exclusively from the
 * login server and MQTT CONNACK/SUBACK. Opaque tokens use a bounded TTL. */
static uint64_t expiration(const char *token,uint64_t fallback)
{
    const char *a=strchr(token,'.'),*b=a?strchr(a+1,'.'):NULL;
    if (!a || !b || b-a>1024) return fallback;
    char text[1024];
    size_t n=0;
    unsigned bits=0,value=0;
    static const char alphabet[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    for (const char *p=a+1;p<b;++p) {
        const char *ch=strchr(alphabet,*p);
        if (!ch) return fallback;
        value=(value<<6)|(unsigned)(ch-alphabet);
        bits+=6;
        if (bits>=8) { bits-=8; text[n++]=(char)(value>>bits); }
    }
    cJSON *obj=document(text,n);
    uint64_t expires;
    bool ok=number(obj,"exp",&expires) && expires<32503680000ull;
    cJSON_Delete(obj);
    xt_service_wipe(text,sizeof(text));
    return ok ? expires : fallback;
}
static bool cancelled(uint32_t epoch)
{
    return atomic_load(&cloud.quit) || epoch!=atomic_load(&cloud.epoch);
}

/* The authenticated worker checks newly received frames until approval.
 * Exactly one worker then owns this temporary session through verification
 * and delivery. The gate protects lifetime, never locks across I/O. */
static bool held(const XtGrantLease *lease)
{
    return lease && atomic_load(&cloud.gate)==GRANT_HELD && cloud.service &&
        lease->epoch==cloud.active && lease->ref.opaque[0]==cloud.service->binding.ref.opaque[0] &&
        lease->ref.opaque[1]==cloud.service->binding.ref.opaque[1];
}
int xt_cloud_grant_take(const XtGrantLease *lease)
{
    if (!lease || !lease->epoch || !lease->ref.opaque[0] || !lease->ref.opaque[1])
        return XIAOTAI_ERR_INVALID_ARG;
    if (!cloud.worker || cancelled(lease->epoch)) return XIAOTAI_ERR_INVALID_STATE;
    int expected=GRANT_PENDING;
    if (!atomic_compare_exchange_strong(&cloud.gate,&expected,GRANT_HELD))
        return expected==GRANT_POLLING?XIAOTAI_ERR_BUSY:XIAOTAI_ERR_INVALID_STATE;
    if (held(lease) && !cancelled(lease->epoch)) return XIAOTAI_OK;
    atomic_store(&cloud.gate,GRANT_PENDING);
    return XIAOTAI_ERR_INVALID_STATE;
}
int xt_cloud_grant_check(const XtGrantLease *lease,XtReason *reason)
{
    if (!reason) return XIAOTAI_ERR_INVALID_ARG;
    *reason=XIAOTAI_CLOUD_SERVICE_BIND_REASON_NONE;
    if (!held(lease) || cancelled(lease->epoch)) return XIAOTAI_ERR_INVALID_STATE;
    return xt_binding_poll(cloud.service,reason);
}
int xt_cloud_grant_read(const XtGrantLease *lease,XtIdentity *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    xt_service_identity_clear(out);
    if (!held(lease) || cancelled(lease->epoch)) return XIAOTAI_ERR_INVALID_STATE;
    return xt_service_bind_read_identity(cloud.service,lease->ref,out);
}
int xt_cloud_grant_deliver(const XtGrantLease *lease,const XtIdentity *retry,uint32_t ms,
                           XtDelivery *delivery,XtReason *reason)
{
    if (delivery) *delivery=XIAOTAI_CLOUD_SERVICE_NOT_SENT;
    if (reason) *reason=XIAOTAI_CLOUD_SERVICE_BIND_REASON_NONE;
    if (!held(lease) || cancelled(lease->epoch)) return XIAOTAI_ERR_INVALID_STATE;
    if (retry) return xt_service_bind_retry(cloud.service,lease->ref,retry,
        XIAOTAI_CLOUD_SERVICE_SAVED,ms,delivery,reason);
    return xt_service_bind_confirm(cloud.service,lease->ref,ms,delivery,reason);
}
void xt_cloud_grant_return(const XtGrantLease *lease)
{
    if (held(lease)) atomic_store(&cloud.gate,GRANT_CLOSED);
}

static int logout(void)
{
    int gate=GRANT_PENDING;
    if (!atomic_compare_exchange_strong(&cloud.gate,&gate,GRANT_CLOSED) && gate!=GRANT_CLOSED)
        return XIAOTAI_ERR_BUSY;
    xiaotai_mutex_lock(&cloud.lock,XIAOTAI_WAIT_FOREVER);
    cloud.ready=NULL;
    xiaotai_mutex_unlock(&cloud.lock);
    xt_analysis_authorize(0,NULL,NULL,NULL);
    cloud.active=0;
    cloud.binding=false;
    /* Cleanup is independent of our business deadline. Keep the session
     * pinned on BUSY and refuse a new one until the executor has drained it. */
    int64_t end=xiaotai_time_us()+250000;
    while (cloud.service) {
        int rc=xt_service_session_destroy(&cloud.service);
        if (rc!=XIAOTAI_ERR_BUSY || xiaotai_time_us()>=end) return rc;
        xiaotai_delay_ms(5);
    }
    return 0;
}
static int authenticate(const XtCloudJob *job,XtCloudEvent *event)
{
    int rc=logout();
    if (rc) return rc;
    xiaotai_cloud_service_session_options opts={
        .http_ms=API_TIMEOUT,.bind_budget_ms=BIND_MS,.cleanup_margin_ms=10000
    };
    if (!TAKE(opts.builtin_url,cloud.config.discovery_url)) return -EINVAL;
    rc=xt_service_session_create(&opts,&cloud.service);
    if (rc) return rc;
    XtService *s=cloud.service;
    s->epoch=job->epoch;
    s->cancelled=cancelled;
    s->pumped=true;
    s->camera_rotation=cloud.config.camera_rotation;
    s->screen_width=cloud.config.screen_width;
    s->screen_height=cloud.config.screen_height;
    xiaotai_cloud_service_login_fields fields={0};
    memcpy(fields.identity.device_id,job->device,sizeof(job->device));
    memcpy(fields.identity.device_key,job->key,sizeof(job->key));
    memcpy(fields.fingerprint,job->fingerprint,sizeof(job->fingerprint));
    cloud.binding=job->op==XT_C_BIND;
    if (cloud.binding) {
        xiaotai_cloud_service_report_fields f={.identity=job->device[0]?&fields.identity:NULL};
        memcpy(f.fingerprint,job->fingerprint,sizeof(job->fingerprint));
        rc=xt_service_bind_report(s,&f,2*API_TIMEOUT);
        if (!rc || (rc==XIAOTAI_ERR_BUSY && s->result.code==40901)) {
            xiaotai_cloud_service_expiry expiry;
            rc=xt_service_bind_code(s,event->binding,sizeof(event->binding),&expiry);
            if (!rc) event->lease_seconds=BIND_MS/1000;
        }
    } else {
        rc=xt_service_session_login(s,&fields,2*API_TIMEOUT);
        if (!rc) {
            uint64_t now=(uint64_t)xiaotai_clock_unix_ms()/1000;
            event->expires=expiration(s->token,now+3900);
            if (event->expires<=now+2) rc=-ETIMEDOUT;
            else {
                XtTransportSecret auth={.identity=fields.identity};
                TAKE(auth.endpoint,s->endpoints.rtc);
                rc=xt_access_issue(s->tag,s->epoch,XT_W_NONE,"",&auth,&event->access.ref);
                xt_secret_clear(&auth);
                if (!rc) xt_analysis_authorize(job->epoch,s->endpoints.recognition,s->device_id,s->token);
            }
        }
    }
    xt_service_identity_clear(&fields.identity);
    event->status=s->result.status;
    event->code=(int)s->result.code;
    if (!rc) {
        cloud.active=job->epoch;
        if (!cloud.binding) {
            xiaotai_mutex_lock(&cloud.lock,XIAOTAI_WAIT_FOREVER);
            cloud.ready=s;
            xiaotai_mutex_unlock(&cloud.lock);
        }
    }
    return rc;
}

static void bind_issue(int rc,XtReason reason)
{
    XtCloudEvent error={.epoch=cloud.active,.type=XT_C_FAULT,.bind_error=reason,.error=rc};
    atomic_store(&cloud.gate,GRANT_CLOSED);
    xt_cloud_deliver(&error);
}
static void activate(void)
{
    XtService *s=cloud.service;
    if (!cloud.binding) {
        if (xt_service_online_start(s,15000)) xt_cloud_gap(s->epoch);
        return;
    }
    XtReason reason;
    int rc=xt_service_bind_open(s,15000,&reason);
    if (rc) { bind_issue(rc,reason); return; }
    XtCloudEvent event={.epoch=cloud.active,.type=XT_C_ONLINE};
    xt_cloud_deliver(&event);
    event.type=XT_C_GRANT;
    rc=xt_service_bind_receive(s,BIND_MS,&event.grant,&reason);
    if (rc) { bind_issue(rc,reason); return; }
    atomic_store(&cloud.gate,GRANT_PENDING);
    xt_cloud_deliver(&event);
}
static int dispatch(const XtCloudJob *job,XtCloudEvent *out)
{
    if (job->op==XT_C_LOGIN || job->op==XT_C_BIND) return authenticate(job,out);
    if (job->op==XT_C_LOGOUT) return logout();
    if (!cloud.active || job->epoch!=cloud.active) return -ESTALE;
    XtService *s=cloud.service;
    if (cloud.binding) return -EPERM;
    if (job->op==XT_C_PROFILE) {
        xiaotai_cloud_service_profile_fields f={.family="xiaotai"};
        if (!TAKE(f.chip,cloud.config.chip) || !TAKE(f.board,cloud.config.board) ||
            !TAKE(f.version,cloud.config.version)) return XIAOTAI_ERR_INVALID_SIZE;
        return xt_service_profile(s,&f,out);
    }
    return xt_service_execute(s,job,out);
}
/* The serial owner never waits behind a contact refresh to decline a call.
 * Pin the published session under the same lock that retires it. No I/O,
 * callbacks, allocation or session destruction occurs under this lock. */
static void decline_work(void *arg)
{
    (void)arg;
    Decline in;
    while (!atomic_load(&cloud.quit)) {
        if (!xiaotai_queue_receive(&cloud.declines,&in,25)) continue;
        if (!cancelled(in.epoch)) {
            XtCloudEvent event={.epoch=in.epoch,.serial=in.serial,.type=XT_C_REJECT};
            XtCloudJob job={.op=XT_C_REJECT};
            memcpy(job.room,in.room,sizeof(in.room));
            memcpy(job.reason,in.reason,sizeof(in.reason));
            xiaotai_mutex_lock(&cloud.lock,XIAOTAI_WAIT_FOREVER);
            XtService *s=cloud.ready;
            int rc=s && s->epoch==in.epoch?xt_service_reject_acquire(s):XIAOTAI_ERR_INVALID_STATE;
            xiaotai_mutex_unlock(&cloud.lock);
            if (!rc) {
                rc=cancelled(in.epoch)?XIAOTAI_ERR_INVALID_STATE:xt_service_reject_send(s,&job,&event);
                xt_service_reject_release(s);
            }
            event.error=rc;
            xt_cloud_deliver(&event);
            xt_service_wipe(&job,sizeof(job));
            xt_service_wipe(&event,sizeof(event));
        }
        xt_service_wipe(&in,sizeof(in));
    }
}
static void work(void *arg)
{
    (void)arg;
    XtCloudJob job;
    XtCloudEvent event;
    while (!atomic_load(&cloud.quit)) {
        int gate=GRANT_PENDING;
        if (!cancelled(cloud.active) &&
            atomic_compare_exchange_strong(&cloud.gate,&gate,GRANT_POLLING)) {
            XtReason why;
            int rc=xt_binding_poll(cloud.service,&why);
            if (rc) bind_issue(rc,why);
            else atomic_store(&cloud.gate,GRANT_PENDING);
        }
        if (cloud.active && !cloud.binding && !cancelled(cloud.active) &&
            xt_service_room_tick(cloud.service,&event)) {
            xt_cloud_deliver(&event);
            xt_service_wipe(&event,sizeof(event));
        }
        if (!xiaotai_queue_receive(&cloud.jobs,&job,25)) continue;
        if (job.epoch==atomic_load(&cloud.epoch)) {
            memset(&event,0,sizeof(event));
            int rc=dispatch(&job,&event);
            event.error=rc;
            event.epoch=job.epoch;
            event.type=job.op;
            event.serial=job.serial;
            xt_cloud_deliver(&event);
            xt_service_wipe(&event,sizeof(event));
            if (cloud.service && (!cloud.binding || job.op==XT_C_BIND) &&
                atomic_load(&cloud.gate)!=GRANT_HELD)
                xt_service_wipe(cloud.service->reply->bytes,sizeof(cloud.service->reply->bytes));
            if (!rc && (job.op==XT_C_LOGIN || job.op==XT_C_BIND) && !cancelled(job.epoch)) activate();
        }
        xt_service_wipe(&job,sizeof(job));
    }
}
int xt_cloud_start(const XtCloudConfig *cfg)
{
    if (cloud.worker || !cfg || !cfg->discovery_url) return -EINVAL;
    cloud.config=*cfg;
    atomic_store(&cloud.epoch,0);
    atomic_store(&cloud.gap,0);
    atomic_store(&cloud.quit,false);
    int rc=xiaotai_mutex_init(&cloud.lock);
    if (rc) return rc;
    rc=xiaotai_queue_init(&cloud.jobs,16,sizeof(XtCloudJob),XIAOTAI_MEM_BULK);
    if (rc) { xiaotai_mutex_deinit(&cloud.lock); return rc; }
    rc=xiaotai_queue_init(&cloud.results,12,sizeof(XtCloudEvent),XIAOTAI_MEM_BULK);
    if (rc) goto jobs;
    rc=xiaotai_queue_init(&cloud.declines,4,sizeof(Decline),XIAOTAI_MEM_BULK);
    if (rc) goto results;
    rc=xt_analysis_start();
    if (rc) goto declines;
    rc=xt_worker_start(&cloud.rejector,decline_work,NULL,512*1024,XT_WORKER_NORMAL);
    if (!rc) {
        rc=xt_worker_start(&cloud.worker,work,NULL,512*1024,XT_WORKER_NORMAL);
        if (!rc) return 0;
        atomic_store(&cloud.quit,true);
        xt_worker_join(&cloud.rejector);
    }
    xt_analysis_stop();
declines:
    xiaotai_queue_deinit(&cloud.declines);
results:
    xiaotai_queue_deinit(&cloud.results);
jobs:
    xiaotai_queue_deinit(&cloud.jobs);
    xiaotai_mutex_deinit(&cloud.lock);
    return rc;
}
int xt_cloud_submit(const XtCloudJob *job)
{
    if (!job || !job->epoch || !cloud.worker) return -EINVAL;
    uint32_t prior=atomic_load(&cloud.epoch);
    if (job->op==XT_C_LOGIN || job->op==XT_C_BIND || job->op==XT_C_LOGOUT)
        atomic_store(&cloud.epoch,job->epoch);
    else if (job->epoch!=prior) return -ESTALE;
    if (job->op==XT_C_REJECT) {
        Decline in={.epoch=job->epoch,.serial=job->serial};
        memcpy(in.room,job->room,sizeof(in.room));
        memcpy(in.reason,job->reason,sizeof(in.reason));
        return xiaotai_queue_send(&cloud.declines,&in,0)?0:-EBUSY;
    }
    if (xiaotai_queue_send(&cloud.jobs,job,0)) return 0;
    atomic_store(&cloud.epoch,prior);
    return -EBUSY;
}
void xt_cloud_stop(void)
{
    if (!cloud.worker) return;
    atomic_store(&cloud.quit,true);
    xt_worker_join(&cloud.worker);
    xt_worker_join(&cloud.rejector);
    logout();
    xt_analysis_stop();
    xiaotai_queue_deinit(&cloud.declines);
    xiaotai_queue_deinit(&cloud.jobs);
    xiaotai_mutex_deinit(&cloud.lock);
    xiaotai_queue_deinit(&cloud.results);
}
