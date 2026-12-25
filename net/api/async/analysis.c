// SPDX-License-Identifier: MIT
/* The large upload/download path must never delay login, hangup or PTT.
 * The owner lends one audio buffer and consumes exactly one completion. */
#include "analysis_internal.h"
#include "xiaotai/api.h"
#include "xiaotai/port/http.h"
#include "xiaotai/port/worker.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/sys.h"
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

enum { FREE, QUEUED, COMPLETE, LOANED };
typedef struct {
    uint32_t epoch;
    char url[512],id[65],token[XIAOTAI_API_TOKEN_MAX];
} Service;
static struct {
    xt_worker_t *worker;
    xiaotai_mutex_t lock;
    xiaotai_signal_t work;
    xiaotai_http_t *http;
    atomic_uint state,progress,cancel;
    atomic_bool stop;
    Service service;
    XtAnalysisJob job;
    uint32_t token;
    XtAnalysisEvent result;
} analysis;
typedef struct {
    char head[1280],tail[80],type[128];
    size_t first,last,pos;
    const XtAnalysisJob *job;
} Form;
static void clear(void *data,size_t size)
{
    volatile unsigned char *p=data;
    while (size--) *p++=0;
}
static int multipart(Form *f,const XtAnalysisJob *job)
{
    const uint16_t one=1;
    if (*(const uint8_t *)&one!=1) return -ENOTSUP;
    char b[64];
    snprintf(b,sizeof(b),"xt-%08x%08x%08x%08x",(unsigned)xiaotai_random(),(unsigned)xiaotai_random(),
             (unsigned)xiaotai_random(),(unsigned)xiaotai_random());
    snprintf(f->type,sizeof(f->type),"multipart/form-data; boundary=%s",b);
#define PART(k,v) "--%s\r\nContent-Disposition: form-data; name=\"" k "\"\r\n\r\n" v "\r\n"
    int n=snprintf(f->head,sizeof(f->head),
        PART("request_id","%s") PART("config_revision","%llu") PART("media_type","audio")
        PART("audio_format","pcm_s16le") PART("sample_rate","16000") PART("channels","1")
        "--%s\r\nContent-Disposition: form-data; name=\"files\"; filename=\"audio.pcm\"\r\n"
        "Content-Type: application/octet-stream\r\n\r\n",
        b,job->request,b,(unsigned long long)job->revision,b,b,b,b,b);
#undef PART
    if (n<0 || (size_t)n>=sizeof(f->head)) return -EINVAL;
    f->first=(size_t)n;
    n=snprintf(f->tail,sizeof(f->tail),"\r\n--%s--\r\n",b);
    if (n<0 || (size_t)n>=sizeof(f->tail)) return -EINVAL;
    f->last=(size_t)n;
    f->job=job;
    return 0;
}
static bool cancelled(void *ctx)
{
    (void)ctx;
    return atomic_load(&analysis.stop) || atomic_load(&analysis.cancel)!=analysis.token;
}
static xiaotai_err_t provide(void *ctx,uint8_t *dst,size_t capacity,size_t *size)
{
    Form *f=ctx;
    if (cancelled(NULL)) return XIAOTAI_ERR_INVALID_STATE;
    const uint8_t *chunks[3]={(const uint8_t *)f->head,f->job->data,(const uint8_t *)f->tail};
    size_t lengths[3]={f->first,f->job->bytes,f->last};
    size_t at=0;
    *size=0;
    for (unsigned i=0;i<3 && capacity;++i) {
        if (f->pos<at+lengths[i]) {
            size_t offset=f->pos-at,n=lengths[i]-offset;
            if (n>capacity) n=capacity;
            memcpy(dst+*size,chunks[i]+offset,n);
            f->pos+=n;
            capacity-=n;
            *size+=n;
            if (i==1) atomic_store(&analysis.progress,(unsigned)(offset+n));
        }
        at+=lengths[i];
    }
    return 0;
}
static int request(const Service *service,const XtAnalysisJob *q,XtAnalysisEvent *e)
{
    if (!service->url[0]) return -ENOTSUP;
    if (service->epoch!=q->epoch || cancelled(NULL)) return -ECANCELED;
    char url[768],bearer[XIAOTAI_API_TOKEN_MAX+10];
    bool upload=q->op==XT_ANALYSIS_SUBMIT,audio=q->op==XT_ANALYSIS_SPEECH;
    const char *suffix=q->op==XT_ANALYSIS_CONFIG?"config":upload?"requests":"requests/";
    int n=snprintf(url,sizeof(url),"%s/v1/recognition/%s%s%s%s",service->url,suffix,
        audio || q->op==XT_ANALYSIS_STATUS?q->request:"",audio?"/audio/":"",audio?q->item:"");
    if (n<0 || (size_t)n>=sizeof(url)) return -E2BIG;
    Form f={0};
    if (upload && multipart(&f,q)) return -EINVAL;
    size_t capacity=audio?8*1024*1024:256*1024;
    uint8_t *bytes=xiaotai_mem_alloc(XIAOTAI_MEM_BULK,capacity);
    if (!bytes) return -ENOMEM;
    snprintf(bearer,sizeof(bearer),"Bearer %s",service->token);
    xiaotai_http_header_t headers[]={{"Authorization",bearer},{"Accept",audio?"audio/wav":"application/json"},
        {"Content-Type",f.type}};
    xiaotai_http_request_t r={.url=url,.method=upload?XIAOTAI_HTTP_POST:XIAOTAI_HTTP_GET,
        .headers=headers,.header_count=upload?3:2,.timeout_ms=20000,.io_timeout_ms=6000,.cancelled=cancelled};
    if (upload) {
        r.source=provide;
        r.source_ctx=&f;
        r.source_size=f.first+q->bytes+f.last;
    }
    xiaotai_http_response_t reply={.body=bytes,.capacity=capacity};
    int rc=xiaotai_http_perform(analysis.http,&r,&reply);
    clear(bearer,sizeof(bearer));
    e->uploaded=atomic_load(&analysis.progress);
    e->status=reply.status;
    e->started=e->uploaded || reply.stage>=XIAOTAI_HTTP_STAGE_SEND;
    if (cancelled(NULL)) rc=-ECANCELED;
    else if (rc) rc=-EIO;
    else if (audio && reply.status==200 && reply.size) {
        e->audio=bytes;
        e->length=reply.size;
        return 0;
    } else if (!audio) rc=xt_analysis_parse((const char *)bytes,reply.size,service->id,q->request,e);
    else rc=-EPROTO;
    clear(bytes,reply.size);
    xiaotai_mem_free(bytes);
    return rc;
}
static void serve(void *unused)
{
    (void)unused;
    while (!atomic_load(&analysis.stop)) {
        (void)xiaotai_signal_take(&analysis.work,XIAOTAI_WAIT_FOREVER);
        if (atomic_load(&analysis.stop) || atomic_load(&analysis.state)!=QUEUED) continue;
        Service service={0};
        if (xiaotai_mutex_lock(&analysis.lock,XIAOTAI_WAIT_FOREVER)) {
            service=analysis.service;
            xiaotai_mutex_unlock(&analysis.lock);
        }
        XtAnalysisEvent *e=&analysis.result;
        const XtAnalysisJob *q=&analysis.job;
        memset(e,0,sizeof(*e));
        e->op=q->op;
        e->epoch=q->epoch;
        e->serial=q->serial;
        e->error=request(&service,q,e);
        clear(&service,sizeof(service));
        atomic_store(&analysis.state,COMPLETE);
    }
}
int xt_analysis_start(void)
{
    if (analysis.worker) return -EALREADY;
    atomic_store(&analysis.state,FREE);
    atomic_store(&analysis.stop,false);
    int rc=xiaotai_mutex_init(&analysis.lock);
    if (rc) return rc;
    rc=xiaotai_signal_init(&analysis.work);
    if (!rc) {
        rc=xiaotai_http_create(NULL,&analysis.http);
        if (!rc) {
            rc=xt_worker_start(&analysis.worker,serve,NULL,512*1024,XT_WORKER_NORMAL);
            if (!rc) return 0;
            xiaotai_http_destroy(analysis.http);
        }
        xiaotai_signal_deinit(&analysis.work);
    }
    xiaotai_mutex_deinit(&analysis.lock);
    return rc;
}
void xt_analysis_authorize(uint32_t epoch,const char *url,const char *id,const char *token)
{
    if (!analysis.worker) return;
    xt_analysis_cancel();
    if (!xiaotai_mutex_lock(&analysis.lock,XIAOTAI_WAIT_FOREVER)) return;
    Service *s=&analysis.service;
    clear(s,sizeof(*s));
    if (epoch && url && !strncmp(url,"https://",8) && strlen(url)<sizeof(s->url) &&
        xt_analysis_id(id) && token && *token && strlen(token)<sizeof(s->token) && !strpbrk(token,"\r\n")) {
        s->epoch=epoch;
        size_t n=strlen(url);
        while (n>8 && url[n-1]=='/') --n;
        memcpy(s->url,url,n);
        memcpy(s->id,id,strlen(id)+1);
        memcpy(s->token,token,strlen(token)+1);
    }
    xiaotai_mutex_unlock(&analysis.lock);
}
int xt_analysis_submit(const XtAnalysisJob *q)
{
    if (!analysis.worker || !q || !q->epoch || !q->serial || (unsigned)q->op>XT_ANALYSIS_SPEECH ||
        !memchr(q->request,0,sizeof(q->request)) || !memchr(q->item,0,sizeof(q->item)) ||
        (q->op!=XT_ANALYSIS_CONFIG && !xt_analysis_id(q->request)) ||
        (q->op==XT_ANALYSIS_SPEECH && !xt_analysis_id(q->item)) ||
        (q->op==XT_ANALYSIS_SUBMIT && (!q->data || q->bytes<32000 || q->bytes>1920000 ||
         q->bytes%2 || !q->revision))) return -EINVAL;
    if (atomic_load(&analysis.state)!=FREE) return -EAGAIN;
    analysis.job=*q;
    analysis.token=atomic_load(&analysis.cancel);
    atomic_store(&analysis.progress,0);
    atomic_store(&analysis.state,QUEUED);
    xiaotai_signal_give(&analysis.work);
    return 0;
}
uint32_t xt_analysis_progress(void) { return atomic_load(&analysis.progress); }
void xt_analysis_cancel(void)
{
    if (!analysis.worker) return;
    ++analysis.cancel;
    xiaotai_http_cancel(analysis.http);
}
XtAnalysisEvent *xt_analysis_next(void)
{
    unsigned expected=COMPLETE;
    if (!atomic_compare_exchange_strong(&analysis.state,&expected,LOANED)) return NULL;
    return &analysis.result;
}
void xt_analysis_release(XtAnalysisEvent *e)
{
    if (e!=&analysis.result || atomic_load(&analysis.state)!=LOANED) return;
    if (e->audio) { clear(e->audio,e->length); xiaotai_mem_free(e->audio); }
    e->audio=NULL;
    analysis.job=(XtAnalysisJob){0};
    atomic_store(&analysis.state,FREE);
}
void xt_analysis_stop(void)
{
    if (!analysis.worker) return;
    atomic_store(&analysis.stop,true);
    xt_analysis_cancel();
    xiaotai_signal_give(&analysis.work);
    xt_worker_join(&analysis.worker);
    if (analysis.result.audio) {
        clear(analysis.result.audio,analysis.result.length);
        xiaotai_mem_free(analysis.result.audio);
    }
    clear(&analysis.result,sizeof(analysis.result));
    clear(&analysis.service,sizeof(analysis.service));
    xiaotai_http_destroy(analysis.http);
    analysis.http=NULL;
    xiaotai_signal_deinit(&analysis.work);
    xiaotai_mutex_deinit(&analysis.lock);
}
