#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "app_wakeword.h"
#include "app_identity.h"
#include "wakeword_store.h"
#include "app_pcm_broker.h"
#include "app_control.h"
#include "app_kws_model.h"
#include "kws_features.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum { P_REQUEST=1u, P_READY=2u, P_ONLINE=4u, P_BOUND=8u, P_STOP=16u,
       P_INVALID=32u, P_IDLE=64u, P_LEVEL_SHIFT=7u, P_TOKEN_SHIFT=9u,
       P_LEVEL_MASK=3u<<P_LEVEL_SHIFT, P_FLAGS=511u, P_GENERATION=512u,
       QUEUE_SIZE=16u, INFER_HOP=2560u };
#define FRESH_NS UINT64_C(300000000)
#define FUTURE_PTS_NS UINT64_C(50000000) /* Matches platform hardware-PTS tolerance. */
#define COOLDOWN_NS UINT64_C(5000000000)
#define PERSIST_RETRY_NS UINT64_C(1000000000)

typedef struct {
    Rv1106PcmFrame frame;
    unsigned permission, stream;
} QueuedPcm;
typedef struct {
    kws_features_t features;
    int16_t pcm[KWS_FEATURE_PCM_SAMPLES];
    int8_t input[KWS_FEATURE_INPUT_SIZE], output[KWS_FEATURE_OUTPUT_SIZE];
    size_t count;
    unsigned since_infer, stream, window_permission, window_sensitivity;
    uint64_t latest_ns, cooldown_until;
} WakeWork;
static struct {
    pthread_mutex_t settings_lock, queue_lock, view_lock;
    pthread_t thread;
    atomic_uint permission, stream, unbind_pending, started, subscribed, gaps;
    atomic_uint invalidate_callbacks;
    atomic_uint default_pending;
    atomic_int settings_error;
    int dirfd, marker_durable, binding_pending; /* settings_lock / serialized initialization */
    QueuedPcm queue[QUEUE_SIZE];
    unsigned queue_head;
    atomic_uint queue_count;
    int queue_contiguous;
    uint64_t queue_epoch, queue_next_sample;
    AppWakewordSnapshot view;
} wake = {.settings_lock=PTHREAD_MUTEX_INITIALIZER,
          .queue_lock=PTHREAD_MUTEX_INITIALIZER,
          .view_lock=PTHREAD_MUTEX_INITIALIZER, .dirfd=-1};

static uint64_t now_ns(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) return 0;
    return (uint64_t)t.tv_sec * UINT64_C(1000000000) + (uint64_t)t.tv_nsec;
}
static int fresh_pts(uint64_t now,uint64_t stamp)
{
    return now && stamp && (stamp>now ? stamp-now<=FUTURE_PTS_NS : now-stamp<=FRESH_NS);
}
static unsigned next_permission(unsigned value)
{
    unsigned next = ((value & ~P_FLAGS) + P_GENERATION) & ~P_FLAGS;
    return (next ? next : P_GENERATION) | (value & P_FLAGS);
}
static void change_permission(unsigned set, unsigned clear, int invalidate)
{
    if(clear&P_REQUEST)clear|=P_LEVEL_MASK;
    unsigned before=atomic_load(&wake.permission), after;
    do {
        after=(before | set) & ~clear;
        if (invalidate) after=next_permission(after);
    } while (!atomic_compare_exchange_weak(&wake.permission, &before, after));
}
static unsigned permission_level(unsigned p)
{
    return (p&P_REQUEST)?((p&P_LEVEL_MASK)>>P_LEVEL_SHIFT):APP_WAKEWORD_SENSITIVITY_OFF;
}
static float level_threshold(unsigned level)
{
    if(level==APP_WAKEWORD_SENSITIVITY_HIGH)return 0.70f;
    if(level==APP_WAKEWORD_SENSITIVITY_MEDIUM)return 0.85f;
    if(level==APP_WAKEWORD_SENSITIVITY_LOW)return 0.95f;
    return 0.0f;
}
static int permitted(unsigned p)
{
    unsigned needed=P_REQUEST|P_READY|P_ONLINE|P_BOUND;
    return (p & needed)==needed && !(p & (P_STOP|P_INVALID));
}
static int capture_permitted(unsigned p)
{
    return permitted(p) && (p & P_IDLE);
}
static int wake_guard(uint64_t token)
{
    unsigned p=atomic_load(&wake.permission);
    /* Deliberately ignore IDLE/audio state: AI admission itself pauses capture. */
    return token && token==(p >> P_TOKEN_SHIFT) && permitted(p);
}
static void view_state(AppWakewordState state, int error)
{
    pthread_mutex_lock(&wake.view_lock);
    wake.view.state=state; wake.view.error=error;
    pthread_mutex_unlock(&wake.view_lock);
}
static void stream_break(void)
{
    atomic_fetch_add(&wake.stream, 1);
}
static void queue_clear(void)
{
    pthread_mutex_lock(&wake.queue_lock);
    wake.queue_count=wake.queue_head=0;
    wake.queue_contiguous=0;
    pthread_mutex_unlock(&wake.queue_lock);
}
static void work_clear(WakeWork *w)
{
    w->count=w->since_infer=0;
    w->window_permission=0;
    w->window_sensitivity=APP_WAKEWORD_SENSITIVITY_OFF;
    w->latest_ns=0;
    memset(w->pcm, 0, sizeof(w->pcm));
    pthread_mutex_lock(&wake.view_lock);
    wake.view.score=0;
    if(wake.view.state==APP_WAKEWORD_LISTENING &&
       capture_permitted(atomic_load(&wake.permission)) && atomic_load(&wake.subscribed))
        wake.view.state=APP_WAKEWORD_WARMUP;
    pthread_mutex_unlock(&wake.view_lock);
}

/* SHA-256 is only a local identity match, never logged or sent to the server.
 * The primary identity loader validates its JSON; this service enforces the
 * private-file boundary and avoids retaining its credential contents. */
/* Returns 1 for a missing preference, 0 for a parsed file, negative errno for
 * corrupt/insecure storage. The separate history marker gates first use. */
static int preference_load(int *level,int *migrate)
{
    char data[71], current[65];
    struct stat st;
    *level=APP_WAKEWORD_SENSITIVITY_OFF;*migrate=0;
    int fd=openat(wake.dirfd,PREF_FILE,O_RDONLY|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW);
    if(fd<0)return errno==ENOENT ? 1 : -errno;
    int result=0;
    if(fstat(fd,&st) || !S_ISREG(st.st_mode) || st.st_uid!=geteuid() ||
       (st.st_mode&077) || st.st_nlink!=1 || st.st_size!=70) result=-EINVAL;
    size_t used=0;
    while(!result && used<70) {
        ssize_t n=read(fd,data+used,70-used);
        if(n<0 && errno==EINTR)continue;
        if(n<=0){result=n<0 ? -errno : -EIO;break;}
        used+=(size_t)n;
    }
    close(fd);
    if(result)return result;
    int version=!memcmp(data,"v1\n",3)?1:!memcmp(data,"v2\n",3)?2:0;
    if(!version || data[3]<'0' || data[3]>(version==1?'1':'3') ||
       data[4]!='\n' || data[69]!='\n')return -EINVAL;
    for(unsigned i=5;i<69;++i)
        if(!((data[i]>='0'&&data[i]<='9')||(data[i]>='a'&&data[i]<='f')))
            return -EINVAL;
    int saved=data[3]-'0';
    if(saved && !app_identity_fingerprint(wake.dirfd,current) && !memcmp(data+5,current,64))
        *level=version==1?APP_WAKEWORD_SENSITIVITY_MEDIUM:saved;
    *migrate=version==1;
    return 0;
}
/* Serialized by settings_lock. A failed write removes the old preference
 * when possible so a failed OFF cannot silently restore old authorization. */
static int preference_save(int level, const char *digest)
{
    int marker=ensure_choice_marker(wake.dirfd,&wake.marker_durable);
    if(marker)return marker;
    static unsigned serial;
    char tmp[80], data[71];
    int fd=-1, result=0;
    snprintf(data,sizeof(data),"v2\n%d\n%s\n",level,
             digest ? digest : "0000000000000000000000000000000000000000000000000000000000000000");
    for(unsigned attempt=0;attempt<8;++attempt) {
        snprintf(tmp,sizeof(tmp),".wakeword-settings-%ld-%u.tmp",(long)getpid(),++serial);
        fd=openat(wake.dirfd,tmp,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
        if(fd>=0 || errno!=EEXIST)break;
    }
    if(fd<0) {
        int err=-errno;
        (void)unlinkat(wake.dirfd,PREF_FILE,0);
        (void)fsync(wake.dirfd);
        return err;
    }
    size_t used=0;
    while(used<70) {
        ssize_t n=write(fd,data+used,70-used);
        if(n<0&&errno==EINTR)continue;
        if(n<=0){result=n<0 ? -errno : -EIO;break;}
        used+=(size_t)n;
    }
    if(!result && fsync(fd))result=-errno;
    if(close(fd)&&!result)result=-errno;
    if(!result && renameat(wake.dirfd,tmp,wake.dirfd,PREF_FILE))result=-errno;
    if(!result && fsync(wake.dirfd))result=-errno;
    if(result) {
        (void)unlinkat(wake.dirfd,tmp,0);
        (void)unlinkat(wake.dirfd,PREF_FILE,0);
        (void)fsync(wake.dirfd);
    }
    return result;
}

/* Platform callback: fixed-size copy and small atomic/queue bookkeeping only.
 * Never waits for queue_lock, performs inference, writes files or calls media. */
static void pcm_observer(void *unused,const Rv1106PcmFrame *frame)
{
    (void)unused;
    if(!frame)return;
    unsigned p=atomic_load(&wake.permission);
    if(!capture_permitted(p))return;
    if(frame->state!=RV1106_LISTEN_READY || frame->sample_count!=RV1106_PCM_SAMPLES ||
       frame->sample_start>UINT64_MAX-RV1106_PCM_SAMPLES) {
        stream_break();return;
    }
    if(!fresh_pts(now_ns(),frame->monotonic_ns)) {
        atomic_fetch_add(&wake.gaps,1);stream_break();return;
    }
    if(pthread_mutex_trylock(&wake.queue_lock)) {
        atomic_fetch_add(&wake.gaps,1);stream_break();return;
    }
    if(p!=atomic_load(&wake.permission) || !capture_permitted(p)) {
        pthread_mutex_unlock(&wake.queue_lock);return;
    }
    if(wake.queue_contiguous && (wake.queue_epoch!=frame->capture_epoch ||
       wake.queue_next_sample!=frame->sample_start)) {
        wake.queue_count=wake.queue_head=0;
        atomic_fetch_add(&wake.gaps,1);stream_break();
    }
    wake.queue_contiguous=1;wake.queue_epoch=frame->capture_epoch;
    wake.queue_next_sample=frame->sample_start+frame->sample_count;
    if(wake.queue_count==QUEUE_SIZE) {
        wake.queue_count=wake.queue_head=0;
        atomic_fetch_add(&wake.gaps,1);stream_break();
    }
    unsigned index=(wake.queue_head+wake.queue_count)%QUEUE_SIZE;
    wake.queue[index].frame=*frame;
    wake.queue[index].permission=p>>P_TOKEN_SHIFT;
    wake.queue[index].stream=atomic_load(&wake.stream);
    ++wake.queue_count;
    pthread_mutex_unlock(&wake.queue_lock);
}
static int queue_pop(QueuedPcm *item)
{
    int result=0;
    pthread_mutex_lock(&wake.queue_lock);
    if(wake.queue_count) {
        *item=wake.queue[wake.queue_head];
        wake.queue_head=(wake.queue_head+1)%QUEUE_SIZE;
        --wake.queue_count;result=1;
    }
    pthread_mutex_unlock(&wake.queue_lock);return result;
}
static int queue_empty(void)
{
    /* Avoid taking the callback's trylock just to inspect an empty queue. */
    return !atomic_load(&wake.queue_count);
}
static void stop_subscription(void)
{
    if(atomic_exchange(&wake.subscribed,0))
        (void)app_pcm_broker_set(APP_PCM_KWS,0,NULL,NULL);
    stream_break();queue_clear();
}
static void unload_model(void)
{
    change_permission(0,P_READY,0);
    app_kws_model_deinit();
    pthread_mutex_lock(&wake.view_lock);
    wake.view.arena_used=wake.view.arena_capacity=0;
    pthread_mutex_unlock(&wake.view_lock);
}
static void record_inference(uint64_t elapsed,float probability,int valid)
{
    pthread_mutex_lock(&wake.view_lock);
    ++wake.view.inferences;
    wake.view.inference_total_us+=elapsed/1000;
    if(elapsed/1000>wake.view.inference_max_us)wake.view.inference_max_us=elapsed/1000;
    if(valid) {
        wake.view.score=probability;
        if(probability>wake.view.max_score)wake.view.max_score=probability;
    }
    else ++wake.view.rejected;
    pthread_mutex_unlock(&wake.view_lock);
}
static void record_input(const WakeWork *w)
{
    uint64_t energy=0;
    int peak=0, minimum=127, maximum=-128;
    for(size_t i=0;i<KWS_FEATURE_PCM_SAMPLES;++i) {
        int32_t sample=w->pcm[i];
        int magnitude=sample<0?-sample:sample;
        if(magnitude>peak)peak=magnitude;
        energy+=(uint64_t)(sample*sample);
    }
    for(size_t i=0;i<KWS_FEATURE_INPUT_SIZE;++i) {
        int value=w->input[i];
        if(value<minimum)minimum=value;
        if(value>maximum)maximum=value;
    }
    float rms=sqrtf((float)energy/(float)KWS_FEATURE_PCM_SAMPLES);
    pthread_mutex_lock(&wake.view_lock);
    wake.view.pcm_peak=peak;wake.view.pcm_rms=rms;
    wake.view.input_min=minimum;wake.view.input_max=maximum;
    pthread_mutex_unlock(&wake.view_lock);
}
/* Append contiguous PCM first. Model execution is deliberately separate, so
 * frames arriving during an Invoke advance one latest window without replaying
 * every intermediate window on recovery. */
static void consume(WakeWork *w,const QueuedPcm *item)
{
    unsigned p=atomic_load(&wake.permission), stream=atomic_load(&wake.stream);
    uint64_t now=now_ns(), stamp=item->frame.monotonic_ns;
    if(!capture_permitted(p) || item->permission!=(p>>P_TOKEN_SHIFT) || item->stream!=stream ||
       !fresh_pts(now,stamp)) {
        if(!fresh_pts(now,stamp))atomic_fetch_add(&wake.gaps,1);
        work_clear(w);return;
    }
    if(w->stream!=stream || w->window_permission!=item->permission)work_clear(w);
    w->stream=stream;w->window_permission=item->permission;
    w->window_sensitivity=permission_level(p);
    size_t n=item->frame.sample_count;
    if(w->count+n>KWS_FEATURE_PCM_SAMPLES) {
        size_t drop=w->count+n-KWS_FEATURE_PCM_SAMPLES;
        memmove(w->pcm,w->pcm+drop,(w->count-drop)*sizeof(w->pcm[0]));
        w->count-=drop;
    }
    memcpy(w->pcm+w->count,item->frame.pcm,n*sizeof(w->pcm[0]));
    w->count+=n;w->since_infer+=(unsigned)n;w->latest_ns=stamp;
    pthread_mutex_lock(&wake.view_lock);
    wake.view.valid_samples+=n;
    pthread_mutex_unlock(&wake.view_lock);
}
static int infer_latest(WakeWork *w,unsigned *attempt_generation)
{
    *attempt_generation=0;
    if(w->count<KWS_FEATURE_PCM_SAMPLES || w->since_infer<INFER_HOP)return 0;
    unsigned p=atomic_load(&wake.permission),stream=atomic_load(&wake.stream);
    uint64_t now=now_ns(),stamp=w->latest_ns;
    if(!capture_permitted(p) || w->window_permission!=(p>>P_TOKEN_SHIFT) ||
       w->window_sensitivity!=permission_level(p) ||
       w->stream!=stream || !fresh_pts(now,stamp)) {
        if(!fresh_pts(now,stamp))atomic_fetch_add(&wake.gaps,1);
        work_clear(w);return 0;
    }
    *attempt_generation=w->window_permission;
    w->since_infer=0;
    uint64_t started=now_ns();
    float probability=0;
    int rc=kws_features_extract(&w->features,w->pcm,KWS_FEATURE_PCM_SAMPLES,
                                w->input,KWS_FEATURE_INPUT_SIZE);
    if(!rc)record_input(w);
    if(!rc)rc=app_kws_model_infer(w->input,KWS_FEATURE_INPUT_SIZE,
                                 w->output,KWS_FEATURE_OUTPUT_SIZE);
    if(!rc)rc=kws_features_score(w->output,KWS_FEATURE_OUTPUT_SIZE,&probability);
    now=now_ns();
    unsigned after=atomic_load(&wake.permission);
    int valid=!rc && now>=started && fresh_pts(now,stamp) &&
              stream==atomic_load(&wake.stream) && (p>>P_TOKEN_SHIFT)==(after>>P_TOKEN_SHIFT) &&
              capture_permitted(after);
    record_inference(now>=started?now-started:0,probability,valid);
    if(rc)return rc<0?rc:-EIO;
    if(!valid){work_clear(w);return 0;}
    view_state(APP_WAKEWORD_LISTENING,0);
    /* One fresh qualifying window is sufficient. Do not require a second
     * overlapping window: a valid short utterance can have a narrow peak. */
    if(!(probability>=level_threshold(w->window_sensitivity)))return 0;

    /* One admission attempt; never replay a stale/failed hit. */
    w->cooldown_until=now+COOLDOWN_NS;
    stream_break();queue_clear();work_clear(w);
    rc=app_control_submit_wake(p>>P_TOKEN_SHIFT);
    pthread_mutex_lock(&wake.view_lock);
    if(!rc)++wake.view.triggered;else ++wake.view.rejected;
    pthread_mutex_unlock(&wake.view_lock);
    view_state(APP_WAKEWORD_COOLDOWN,0);
    return 0;
}
static int set_sensitivity(int level,int automatic);
static void *worker(void *unused)
{
    WakeWork *w=unused;
    unsigned failed_generation=0;
    int model_loaded=0, failed_error=0;
    uint64_t next_revoke_save=0,next_default_try=0;
    kws_features_init(&w->features);
    while(!(atomic_load(&wake.permission)&P_STOP)) {
        if(now_ns()>=next_revoke_save && atomic_exchange(&wake.unbind_pending,0)) {
            /* Revoke the microphone slot before potentially slow storage I/O.
             * Callback permission was already cut by the caller's atomics. */
            if(atomic_load(&wake.subscribed))stop_subscription();
            work_clear(w);
            if(model_loaded){unload_model();model_loaded=0;}
            pthread_mutex_lock(&wake.settings_lock);
            unsigned invalidation=atomic_load(&wake.permission);
            int err=preference_save(0,NULL);
            atomic_store(&wake.settings_error,err);
            if(err) {
                /* Keep the revocation gate closed until OFF is durable. A
                 * read-only filesystem can prevent both save and unlink. */
                atomic_store(&wake.unbind_pending,1);
                next_revoke_save=now_ns()+PERSIST_RETRY_NS;
            } else {
                unsigned cleared=invalidation&~P_INVALID;
                if(!atomic_compare_exchange_strong(&wake.permission,&invalidation,cleared) &&
                   (invalidation&P_INVALID))atomic_store(&wake.unbind_pending,1);
                next_revoke_save=0;
            }
            pthread_mutex_unlock(&wake.settings_lock);
        }
        unsigned p=atomic_load(&wake.permission);
        if(atomic_load(&wake.default_pending) && (p&P_BOUND) &&
           !(p&(P_STOP|P_INVALID)) && now_ns()>=next_default_try) {
            (void)set_sensitivity(APP_WAKEWORD_SENSITIVITY_MEDIUM,1);
            next_default_try=now_ns()+PERSIST_RETRY_NS;
            p=atomic_load(&wake.permission);
        }
        unsigned need=P_REQUEST|P_ONLINE|P_BOUND|P_IDLE;
        int wanted=(p&need)==need && !(p&(P_STOP|P_INVALID));
        if(!wanted || now_ns()<w->cooldown_until) {
            if(atomic_load(&wake.subscribed)){stop_subscription();work_clear(w);}
            if(!(p&P_REQUEST) && model_loaded) {
                unload_model();model_loaded=0;
            }
            if(!(p&P_REQUEST)) {
                int err=atomic_load(&wake.settings_error);
                view_state(err?APP_WAKEWORD_ERROR:APP_WAKEWORD_OFF,err);
            }
            else if(now_ns()<w->cooldown_until)view_state(APP_WAKEWORD_COOLDOWN,0);
            else view_state(APP_WAKEWORD_WAITING,0);
            goto rest;
        }
        if(failed_generation==(p>>P_TOKEN_SHIFT)) {
            view_state(APP_WAKEWORD_ERROR,failed_error);goto rest;
        }
        if(!model_loaded) {
            int rc=app_kws_model_init();
            if(rc){unload_model();failed_generation=p>>P_TOKEN_SHIFT;failed_error=rc;view_state(APP_WAKEWORD_ERROR,rc);goto rest;}
            model_loaded=1;
            change_permission(P_READY,0,0);
            pthread_mutex_lock(&wake.view_lock);
            wake.view.arena_used=app_kws_model_arena_used();
            wake.view.arena_capacity=app_kws_model_arena_capacity();
            pthread_mutex_unlock(&wake.view_lock);
            /* Context/permission could have changed during model allocation. */
            if(!capture_permitted(atomic_load(&wake.permission)))continue;
        }
        if(!atomic_load(&wake.subscribed)) {
            work_clear(w);queue_clear();stream_break();
            unsigned attempt_generation=atomic_load(&wake.permission)>>P_TOKEN_SHIFT;
            int rc=app_pcm_broker_set(APP_PCM_KWS,1,pcm_observer,NULL);
            if(rc) {
                failed_generation=attempt_generation;
                failed_error=rc;
                unload_model();model_loaded=0;
                view_state(APP_WAKEWORD_ERROR,rc);goto rest;
            }
            atomic_store(&wake.subscribed,1);
            view_state(APP_WAKEWORD_WARMUP,0);
            if(!capture_permitted(atomic_load(&wake.permission)))continue;
        }
        if(w->stream!=atomic_load(&wake.stream)) {
            work_clear(w);w->stream=atomic_load(&wake.stream);
        }
        QueuedPcm item;
        unsigned drained=0;
        while(drained<QUEUE_SIZE && queue_pop(&item)) {
            consume(w,&item);++drained;
        }
        /* Bound each drain pass; if another frame arrived, finish advancing the
         * window before starting expensive work. No catch-up inference queue. */
        if(!queue_empty())continue;
        unsigned attempt_generation=0;
        int rc=infer_latest(w,&attempt_generation);
        if(rc) {
            /* An old inference failure must not poison a newer explicit
             * OFF/ON or reconnect generation that arrived while it ran. */
            failed_generation=attempt_generation;
            failed_error=rc;
            change_permission(0,P_READY,0);stop_subscription();work_clear(w);
            unload_model();model_loaded=0;
            view_state(APP_WAKEWORD_ERROR,rc);
        }
        if(drained || rc)continue;
rest:;
        struct timespec pause={0,10000000};
        nanosleep(&pause,NULL);
    }
    change_permission(0,P_READY,0);stop_subscription();
    if(model_loaded)unload_model();
    memset(w,0,sizeof(*w));free(w);
    view_state(APP_WAKEWORD_STOPPED,0);
    return NULL;
}

int app_wakeword_init(const char *directory)
{
    if(!directory || !directory[0])return -EINVAL;
    if(atomic_load(&wake.started))return -EALREADY;
    int fd=open(directory,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
    if(fd<0)return -errno;
    struct stat st;
    if(fstat(fd,&st) || st.st_uid!=geteuid() || (st.st_mode&077)) {
        close(fd);return -EACCES;
    }
    wake.dirfd=fd;wake.marker_durable=0;wake.binding_pending=0;
    int level=APP_WAKEWORD_SENSITIVITY_OFF,migrate=0;
    int loaded=preference_load(&level,&migrate),pref_error=loaded<0?loaded:0;
    int pending_revoke=0;
    struct stat marker_stat;
    int seen=!fstatat(wake.dirfd,CHOICE_MARKER,&marker_stat,AT_SYMLINK_NOFOLLOW);
    int marker_stat_error=!seen&&errno!=ENOENT?-errno:0;
    if(loaded!=1 || seen) {
        int rc=ensure_choice_marker(wake.dirfd,&wake.marker_durable);
        if(rc){pref_error=rc;level=APP_WAKEWORD_SENSITIVITY_OFF;pending_revoke=1;}
    }
    if(marker_stat_error){pref_error=marker_stat_error;level=APP_WAKEWORD_SENSITIVITY_OFF;}
    if(!loaded && migrate) {
        char digest[65];
        int rc=level?app_identity_fingerprint(wake.dirfd,digest):0;
        if(!rc)rc=preference_save(level,level?digest:NULL);
        if(rc){pref_error=rc;level=APP_WAKEWORD_SENSITIVITY_OFF;pending_revoke=1;}
    }
    WakeWork *w=calloc(1,sizeof(*w));
    if(!w){close(wake.dirfd);wake.dirfd=-1;return -ENOMEM;}
    atomic_store(&wake.permission,P_GENERATION|(level?(P_REQUEST|((unsigned)level<<P_LEVEL_SHIFT)):0)|
                 (pending_revoke?P_INVALID:0));
    atomic_store(&wake.stream,1);atomic_store(&wake.unbind_pending,pending_revoke);
    atomic_store(&wake.default_pending,loaded==1&&!seen&&!marker_stat_error&&!pref_error);
    atomic_store(&wake.invalidate_callbacks,0);
    atomic_store(&wake.subscribed,0);atomic_store(&wake.gaps,0);
    atomic_store(&wake.settings_error,pref_error);
    queue_clear();
    pthread_mutex_lock(&wake.view_lock);
    memset(&wake.view,0,sizeof(wake.view));
    wake.view.state=level?APP_WAKEWORD_WAITING:APP_WAKEWORD_OFF;
    wake.view.error=pref_error;
    pthread_mutex_unlock(&wake.view_lock);
    app_control_set_wake_guard(wake_guard);
    int rc=pthread_create(&wake.thread,NULL,worker,w);
    if(rc) {
        change_permission(P_STOP,P_REQUEST,1);
        app_control_set_wake_guard(NULL);close(wake.dirfd);wake.dirfd=-1;
        free(w);
        return -rc;
    }
    atomic_store(&wake.started,1);return 0;
}
void app_wakeword_shutdown(void)
{
    if(!atomic_exchange(&wake.started,0))return;
    change_permission(P_STOP,P_REQUEST,1);stream_break();
    pthread_join(wake.thread,NULL);
    app_control_set_wake_guard(NULL);
    /* Drain a notification that entered before STOP but was descheduled before
     * publishing its atomic revocation; it may outlive the worker loop. */
    while(atomic_load(&wake.invalidate_callbacks)) {
        struct timespec pause={0,1000000};nanosleep(&pause,NULL);
    }
    pthread_mutex_lock(&wake.settings_lock);
    if((atomic_load(&wake.permission)&P_INVALID)||atomic_load(&wake.unbind_pending)) {
        int err=preference_save(0,NULL);
        atomic_store(&wake.settings_error,err);
        view_state(APP_WAKEWORD_STOPPED,err);
    }
    close(wake.dirfd);wake.dirfd=-1;
    pthread_mutex_unlock(&wake.settings_lock);
}
static int set_sensitivity(int level,int automatic)
{
    if(level<APP_WAKEWORD_SENSITIVITY_OFF || level>APP_WAKEWORD_SENSITIVITY_LOW)return -EINVAL;
    int enabled=level!=APP_WAKEWORD_SENSITIVITY_OFF;
    if(!atomic_load(&wake.started))return -ENODEV;
    if(!automatic)atomic_store(&wake.default_pending,0);
    if(!enabled){change_permission(0,P_REQUEST,1);stream_break();}
    pthread_mutex_lock(&wake.settings_lock);
    unsigned before=atomic_load(&wake.permission);
    if(!atomic_load(&wake.started)||(before&P_STOP)) {
        pthread_mutex_unlock(&wake.settings_lock);return -ENODEV;
    }
    if(automatic && (!atomic_load(&wake.default_pending) || !(before&P_BOUND) ||
                     (before&(P_INVALID|P_REQUEST)))) {
        pthread_mutex_unlock(&wake.settings_lock);return -ECANCELED;
    }
    if(!enabled) {
        /* Another ON may have acquired settings_lock after the immediate OFF
         * cut but before us. Disk and runtime must share this serialization. */
        change_permission(0,P_REQUEST,1);stream_break();
        before=atomic_load(&wake.permission);
    }
    if(enabled&&((before&P_INVALID)||wake.binding_pending)) {
        pthread_mutex_unlock(&wake.settings_lock);return -EAGAIN;
    }
    char digest[65];
    int result=enabled?app_identity_fingerprint(wake.dirfd,digest):0, storage_error=0;
    if(!result) {
        result=preference_save(level,enabled?digest:NULL);
        if(result)storage_error=result;
    }
    unsigned after=atomic_load(&wake.permission);
    if(enabled && !result && ((before>>P_TOKEN_SHIFT)!=(after>>P_TOKEN_SHIFT) ||
       (after&(P_STOP|P_INVALID)) || (automatic&&!atomic_load(&wake.default_pending)))) {
        storage_error=preference_save(0,NULL);result=-ECANCELED;
    }
    if(enabled && !result) {
        unsigned grant=next_permission((after&~P_LEVEL_MASK)|P_REQUEST|((unsigned)level<<P_LEVEL_SHIFT));
        if(!atomic_compare_exchange_strong(&wake.permission,&after,grant)) {
            storage_error=preference_save(0,NULL);result=-ECANCELED;
        } else {
            stream_break();
        }
    }
    if(result && enabled) {change_permission(0,P_REQUEST,1);stream_break();}
    if(storage_error) {
        /* Manual OFF and a failed/cancelled ON need the same durable revoke
         * retry as unbind. Do not let a new ON overwrite this pending OFF. */
        change_permission(P_INVALID,P_REQUEST,1);
        atomic_store(&wake.unbind_pending,1);stream_break();
        result=storage_error;
    }
    if(automatic && result!=-ENOENT)atomic_store(&wake.default_pending,0);
    if(!(automatic&&result==-ENOENT))atomic_store(&wake.settings_error,result);
    pthread_mutex_unlock(&wake.settings_lock);
    if(result && !(automatic&&result==-ENOENT))view_state(APP_WAKEWORD_ERROR,result);
    return result;
}
int app_wakeword_set_sensitivity(int level){return set_sensitivity(level,0);}
int app_wakeword_set_enabled(int enabled)
{
    if(enabled!=0&&enabled!=1)return -EINVAL;
    return app_wakeword_set_sensitivity(enabled?APP_WAKEWORD_SENSITIVITY_MEDIUM:APP_WAKEWORD_SENSITIVITY_OFF);
}
void app_wakeword_set_context(int online,int bound,int idle)
{
    if(!atomic_load(&wake.started))return;
    unsigned before=atomic_load(&wake.permission),after;
    unsigned flags=(online?P_ONLINE:0)|(bound?P_BOUND:0)|(idle?P_IDLE:0);
    do {
        after=(before&~(P_ONLINE|P_BOUND|P_IDLE))|flags;
        if(((before&P_ONLINE)&&!online)||((before&P_BOUND)&&!bound))
            after=next_permission(after);
    } while(!atomic_compare_exchange_weak(&wake.permission,&before,after));
    if((before^after)&(P_ONLINE|P_BOUND|P_IDLE))stream_break();
}
void app_wakeword_invalidate_binding(void)
{
    atomic_fetch_add(&wake.invalidate_callbacks,1);
    if(atomic_load(&wake.started)) {
        atomic_store(&wake.default_pending,0);
        change_permission(P_INVALID,P_REQUEST|P_BOUND,1);
        stream_break();atomic_store(&wake.unbind_pending,1);
    }
    atomic_fetch_sub(&wake.invalidate_callbacks,1);
}
/* Serialize with explicit sensitivity writes and the async unbind worker.
 * Keep grants blocked until the replacement binding is authenticated. */
int app_wakeword_prepare_binding(int dirfd)
{
    pthread_mutex_lock(&wake.settings_lock);
    wake.binding_pending=1;
    int has_choice=0;
    int rc=revoke_wake_choice(dirfd,&wake.marker_durable,&has_choice);
    if(has_choice && atomic_load(&wake.started)) {
        atomic_store(&wake.default_pending,0);
        change_permission(0,P_REQUEST,1);stream_break();
    }
    pthread_mutex_unlock(&wake.settings_lock);
    return rc;
}
void app_wakeword_binding_authenticated(void)
{
    pthread_mutex_lock(&wake.settings_lock);
    wake.binding_pending=0;
    pthread_mutex_unlock(&wake.settings_lock);
}
void app_wakeword_snapshot(AppWakewordSnapshot *out)
{
    if(!out)return;
    pthread_mutex_lock(&wake.view_lock);*out=wake.view;
    pthread_mutex_unlock(&wake.view_lock);
    unsigned p=atomic_load(&wake.permission);
    out->requested=!!(p&P_REQUEST);out->ready=!!(p&P_READY);
    out->subscribed=!!atomic_load(&wake.subscribed);
    out->sensitivity=(int)permission_level(p);out->threshold=level_threshold((unsigned)out->sensitivity);
    out->permission_generation=p>>P_TOKEN_SHIFT;out->gaps=atomic_load(&wake.gaps);
}
