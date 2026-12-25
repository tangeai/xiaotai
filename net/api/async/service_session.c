// SPDX-License-Identifier: MIT
/* Session operations run on a serial service worker. The short gate protects
 * admission only. No resolver, HTTP, broker, storage or user callback holds it. */
#include "xiaotai/port/mem.h"
#include "service_internal.h"
#include "access_store.h"
#include "xiaotai/discovery.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/sys.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static atomic_uint_fast64_t tags;

void xt_service_wipe(void *data, size_t n)
{
    volatile unsigned char *bytes=data;
    while (n--) *bytes++=0;
}
void xt_service_identity_clear(XtIdentity *id)
{
    if (id) xt_service_wipe(id,sizeof(*id));
}

static int normalized(char *dst, const char *src, size_t cap)
{
    const char *end=memchr(src,0,cap);
    if (!end) return XIAOTAI_ERR_INVALID_SIZE;
    if (end==src) return XIAOTAI_ERR_INVALID_ARG;
    for (const char *p=src;p!=end;++p)
        if ((unsigned char)*p<33 || (unsigned char)*p>126) return XIAOTAI_ERR_INVALID_ARG;
    memcpy(dst,src,(size_t)(end-src));
    return XIAOTAI_OK;
}
int xt_identity_copy(XtIdentity *dst, const XtIdentity *src)
{
    memset(dst,0,sizeof(*dst));
    if (!src) return XIAOTAI_ERR_INVALID_ARG;
    int rc=normalized(dst->device_id,src->device_id,sizeof(dst->device_id));
    if (!rc) rc=normalized(dst->device_key,src->device_key,sizeof(dst->device_key));
    if (rc) xt_service_identity_clear(dst);
    return rc;
}

/* Both operands came from normalized fixed arrays. Accumulate lengths and
 * differences across every byte, including padding, for both fields. */
static unsigned different(const char *a,const char *b,size_t n)
{
    volatile unsigned diff=0;
    unsigned left=0,right=0;
    for (size_t i=0;i<n;++i) {
        unsigned x=(unsigned char)a[i],y=(unsigned char)b[i];
        left+=x!=0;
        right+=y!=0;
        diff|=x^y;
    }
    return diff|(left^right);
}
bool xt_identity_equal(const XtIdentity *a,const XtIdentity *b)
{
    unsigned id=different(a->device_id,b->device_id,sizeof(a->device_id));
    unsigned key=different(a->device_key,b->device_key,sizeof(a->device_key));
    return (id|key)==0;
}

int xt_service_begin(XtService *s, bool changing)
{
    if (!s) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_mutex_lock(&s->gate,XIAOTAI_WAIT_FOREVER);
    int rc=s->closing?XIAOTAI_ERR_INVALID_STATE:
        s->busy || (changing && s->rejecting)?XIAOTAI_ERR_BUSY:XIAOTAI_OK;
    if (!rc) {
        s->busy=true;
        s->changing=changing;
    }
    xiaotai_mutex_unlock(&s->gate);
    return rc;
}
int xt_service_end(XtService *s, int rc)
{
    xiaotai_mutex_lock(&s->gate,XIAOTAI_WAIT_FOREVER);
    s->changing=s->busy=false;
    xiaotai_mutex_unlock(&s->gate);
    return rc;
}
bool xt_service_cancelled(XtService *s)
{
    return s->cancelled && s->cancelled(s->epoch);
}

int xt_service_session_create(const xiaotai_cloud_service_session_options *opts,
                                         XtService **out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out=NULL;
    if (!opts || !opts->bind_budget_ms || !opts->cleanup_margin_ms) return XIAOTAI_ERR_INVALID_ARG;
    if (!memchr(opts->override_base,0,sizeof(opts->override_base)) ||
        !memchr(opts->builtin_url,0,sizeof(opts->builtin_url))) return XIAOTAI_ERR_INVALID_SIZE;
    char url[256],check[XT_C_ADDRESS];
    bool override=opts->override_base[0]!=0;
    int n=snprintf(url,sizeof(url),"%s%s",override?opts->override_base:opts->builtin_url,
                   override?"/services":"");
    if (n<0 || (size_t)n>=sizeof(url)) return XIAOTAI_ERR_INVALID_SIZE;
    if (strncmp(url,"https://",8) || xiaotai_endpoint_http(url,false,check,sizeof(check)))
        return XIAOTAI_ERR_INVALID_ARG;
    XtService *s=xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL,1,sizeof(*s));
    if (!s) return XIAOTAI_ERR_NO_MEM;
    uint_fast64_t tag=atomic_load(&tags);
    do {
        if (tag==UINT64_MAX) { xiaotai_mem_free(s); return XIAOTAI_ERR_NO_MEM; }
    } while (!atomic_compare_exchange_weak(&tags,&tag,tag+1));
    int rc=xiaotai_mutex_init(&s->gate);
    if (rc) { xiaotai_mem_free(s); return rc; }
    s->reply=xiaotai_mem_calloc(XIAOTAI_MEM_BULK,1,sizeof(*s->reply));
    if (!s->reply) {
        xiaotai_mutex_deinit(&s->gate);
        xiaotai_mem_free(s);
        return XIAOTAI_ERR_NO_MEM;
    }
    atomic_init(&s->quit,false);
    s->tag=tag+1;
    s->options=*opts;
    if (!s->options.http_ms) s->options.http_ms=XIAOTAI_API_TIMEOUT_MS;
    memcpy(s->url,url,(size_t)n+1);
    *out=s;
    return XIAOTAI_OK;
}

int xt_service_session_destroy(XtService **slot)
{
    if (!slot) return XIAOTAI_ERR_INVALID_ARG;
    XtService *s=*slot;
    if (!s) return XIAOTAI_OK;
    xiaotai_mutex_lock(&s->gate,XIAOTAI_WAIT_FOREVER);
    s->closing=true;
    bool busy=s->busy || s->rejecting;
    if (!busy) s->busy=true;
    xiaotai_mutex_unlock(&s->gate);
    if (busy) return XIAOTAI_ERR_BUSY;
    atomic_store(&s->quit,true);
    if (s->renewal) xt_worker_join(&s->renewal);
    if ((s->stop_online && s->stop_online(s)) || xt_binding_retire(s,true))
        return xt_service_end(s,XIAOTAI_ERR_BUSY);
    xt_access_revoke(s->tag);
    xiaotai_mutex_deinit(&s->gate);
    xt_service_wipe(s->reply,sizeof(*s->reply));
    xiaotai_mem_free(s->reply);
    xt_service_wipe(s,sizeof(*s));
    xiaotai_mem_free(s);
    *slot=NULL;
    return XIAOTAI_OK;
}

/* The common API uses a canonical base to check paths. Send only to the
 * original validated TLS origin, never to the canonicalized HTTP string. */
int xt_http_exchange(void *ctx,const xiaotai_api_request_t *r,xiaotai_api_reply_t *reply)
{
    const XtOrigin *origin=ctx;
    char url[XT_C_ADDRESS+XIAOTAI_ENDPOINT_PATH_MAX];
    if (!r || !origin || strncmp(origin->origin,"https://",8) ||
        !xiaotai_endpoint_path_valid(r->path) || xiaotai_endpoint_join(origin->origin,r->path,url,sizeof(url)))
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_api_request_t routed=*r;
    routed.url=url;
    return xiaotai_api_http_transport(NULL,&routed,reply);
}
xiaotai_api_t xt_http_api(XtService *s,XtOrigin *origin,const char *base)
{
    origin->origin=base;
    if (xiaotai_endpoint_http(base,true,origin->canonical,sizeof(origin->canonical)))
        origin->canonical[0]=0;
    return (xiaotai_api_t){.transport=xt_http_exchange,.transport_ctx=origin,.body=s->reply->bytes,
                           .capacity=sizeof(s->reply->bytes),.timeout_ms=s->options.http_ms};
}
static int discover(XtService *s, uint32_t ms, XtEndpoints *endpoints)
{
    xiaotai_api_request_t r={.method=XIAOTAI_API_GET,.url=s->url,.timeout_ms=ms};
    xiaotai_api_reply_t rep={.body=s->reply->bytes,.capacity=XIAOTAI_DISCOVERY_DOCUMENT_MAX};
    if (rep.capacity>sizeof(s->reply->bytes)) rep.capacity=sizeof(s->reply->bytes);
    int rc=xiaotai_api_http_transport(NULL,&r,&rep);
    if (rc) return rc;
    if (rep.redirect || rep.status!=200 || xt_endpoints_read(s->reply->bytes,rep.size,endpoints) ||
        strncmp(endpoints->device,"https://",8) || strncmp(endpoints->mqtt,"mqtts://",8) ||
        strncmp(endpoints->rtc,"https://",8)) return XIAOTAI_ERR_INVALID_RESPONSE;
    return XIAOTAI_OK;
}

static int authenticate(XtService *s,const XtIdentity *source,const char mac[18],uint32_t ms,bool binding)
{
    if (!ms || !mac || (!source && !binding)) return XIAOTAI_ERR_INVALID_ARG;
    int rc=xt_service_begin(s,true);
    if (rc) return rc;
    s->result=(xiaotai_api_result_t){0};
    int64_t deadline=xiaotai_time_us()+(int64_t)ms*1000;
    XtIdentity identity={0};
    XtEndpoints endpoints={0};
    XtBinding *b=&s->binding;
    xiaotai_api_binding_t report={0};
    char token[sizeof(s->token)]={0},fingerprint[18]={0};
    rc=normalized(fingerprint,mac,sizeof(fingerprint));
    if (rc) goto done;
    if (source && (rc=xt_identity_copy(&identity,source))) goto done;
    if (b->client || (binding && (s->logged_in || b->consumed))) {
        rc=XIAOTAI_ERR_BUSY;
        goto done;
    }
    if (!xiaotai_clock_synced()) { rc=XIAOTAI_ERR_INVALID_STATE; goto done; }
    if (!binding && s->stop_online && (rc=s->stop_online(s))) goto done;
    rc=discover(s,ms,&endpoints);
    if (rc) goto done;
    bool same=xt_identity_equal(&identity,&b->expected);
    same=same && !strcmp(fingerprint,b->fingerprint) &&
         !strcmp(s->endpoints.device,endpoints.device) && !strcmp(s->endpoints.mqtt,endpoints.mqtt);
    if (binding && (!same || xiaotai_time_us()>=b->expires)) xt_binding_retire(s,true);
    if (xt_service_cancelled(s)) { rc=XIAOTAI_ERR_INVALID_STATE; goto done; }
    int64_t left=deadline-xiaotai_time_us();
    if (left<=0) { rc=XIAOTAI_ERR_TIMEOUT; goto done; }
    xiaotai_api_auth_t auth={.device_id=identity.device_id,.device_key=identity.device_key,
        .fingerprint=fingerprint,.unix_s=(uint64_t)xiaotai_clock_unix_ms()/1000,
        .nonce_high=xiaotai_random(),.nonce_low=xiaotai_random()};
    XtOrigin origin;
    xiaotai_api_t api=xt_http_api(s,&origin,endpoints.device);
    api.timeout_ms=(uint32_t)((left+999)/1000);
    if (binding) {
        rc=xiaotai_api_report(&api,origin.canonical,&auth,&report,&s->result);
        if (s->result.status==200 && s->result.has_code && s->result.code==40901) {
            rc=XIAOTAI_ERR_BUSY;
            goto done;
        }
        if (rc) goto done;
        if (!report.code[0] || !report.temp_token[0] || !report.temp_client_id[0] ||
            strpbrk(report.temp_client_id,"/+# \t\r\n")) {
            rc=XIAOTAI_ERR_INVALID_RESPONSE;
            goto done;
        }
    } else {
        rc=xiaotai_api_login(&api,origin.canonical,&auth,token,sizeof(token),&s->result);
        if (rc) goto done;
    }
    int64_t now=xiaotai_time_us();
    if (now>=deadline) { rc=XIAOTAI_ERR_TIMEOUT; goto done; }
    if (xt_service_cancelled(s)) { rc=XIAOTAI_ERR_INVALID_STATE; goto done; }
    xt_binding_retire(s,true);
    s->endpoints=endpoints;
    if (binding) {
        b->expected=identity;
        b->report=report;
        memcpy(b->fingerprint,fingerprint,sizeof(fingerprint));
        b->expires=now+(int64_t)s->options.bind_budget_ms*1000;
    } else {
        xt_access_revoke(s->tag);
        memset(&s->room,0,sizeof(s->room));
        memcpy(s->token,token,sizeof(s->token));
        memcpy(s->device_id,identity.device_id,sizeof(s->device_id));
        s->logged_in=true;
    }
done:
    xt_service_wipe(s->reply->bytes,sizeof(s->reply->bytes));
    xt_service_wipe(token,sizeof(token));
    xt_service_wipe(&report,sizeof(report));
    xt_service_identity_clear(&identity);
    return xt_service_end(s,rc);
}

int xt_service_session_login(XtService *s,const xiaotai_cloud_service_login_fields *in,
                                        uint32_t ms)
{
    if (!in) return XIAOTAI_ERR_INVALID_ARG;
    return authenticate(s,&in->identity,in->fingerprint,ms,false);
}

int xt_service_bind_report(XtService *s,const xiaotai_cloud_service_report_fields *in,
                                      uint32_t ms)
{
    if (!in) return XIAOTAI_ERR_INVALID_ARG;
    return authenticate(s,in->identity,in->fingerprint,ms,true);
}

int xt_service_bind_code(XtService *s,char *code,size_t cap,xiaotai_cloud_service_expiry *expiry)
{
    if (expiry) *expiry=(xiaotai_cloud_service_expiry){0};
    if (code && cap) code[0]=0;
    if (!code || !expiry) return XIAOTAI_ERR_INVALID_ARG;
    int rc=xt_service_begin(s,false);
    if (rc) return rc;
    XtBinding *b=&s->binding;
    if (!b->report.code[0] || b->confirmed || xiaotai_time_us()>=b->expires)
        rc=XIAOTAI_ERR_INVALID_STATE;
    else if (cap<=strlen(b->report.code)) rc=XIAOTAI_ERR_INVALID_SIZE;
    else memcpy(code,b->report.code,strlen(b->report.code)+1);
    return xt_service_end(s,rc);
}
