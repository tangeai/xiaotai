#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "app_control.h"
#include "device_action_scope.h"
#include "device_wake_action.h"
#include "device_ai_start_action.h"
#include <cjson/cJSON.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define ACTION_CAPACITY 16
typedef void (*StatusWriter)(cJSON *object);
static _Atomic(StatusWriter) status_writer;
typedef int (*LocalHandler)(const char *,cJSON *);
static _Atomic(LocalHandler) local_handler;
void app_control_local_handler(int (*handler)(const char *,cJSON *)) {
    atomic_store_explicit(&local_handler,handler,memory_order_release);
}
void app_control_status_writer(void (*writer)(cJSON *object)) {
    atomic_store_explicit(&status_writer,writer,memory_order_release);
}
#define PTT_DOWN_MAX_AGE_MS 750u
#define WAKE_MAX_AGE_MS 750u
typedef int (*WakeGuard)(uint64_t token);
static _Atomic(WakeGuard) wake_guard;
static void (*event_observer)(const DeviceProductEvent *event);
void app_control_observe(void (*callback)(const DeviceProductEvent *event)) { event_observer = callback; }
static struct {
    pthread_mutex_t lock;
    pthread_cond_t wake;
    pthread_t thread;
    int listening, lockfd, stop, started, ready;
    char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    DeviceProductAction queue[ACTION_CAPACITY];
    uint64_t queued_at_ms[ACTION_CAPACITY];
    unsigned head, count;
    uint64_t wake_serial, wake_id, wake_token, wake_at_ms;
    int wake_claimed;
    DeviceActionScope ai_start_scope;
    int ai_start_active, ai_start_cancelled, ai_start_committed;
    int ptt_up_pending;
    DeviceProductEvent last;
    uint64_t event_count;
    unsigned dropped_events;
    int recovery_domain, recovery_code;
    void (*exit_handler)(void);
} control = {.lock = PTHREAD_MUTEX_INITIALIZER, .listening = -1, .lockfd = -1, .ready = 1};

static void control_erase(void *memory,size_t size) {
    volatile unsigned char *p=memory;
    while(size--) *p++=0;
}
static uint64_t control_millis(void) {
    struct timespec now;
    if(clock_gettime(CLOCK_MONOTONIC,&now)) return 0;
    return (uint64_t)now.tv_sec*1000u+(uint64_t)now.tv_nsec/1000000u;
}
static void clear_wake_locked(void) {
    control.wake_id=control.wake_token=control.wake_at_ms=0;control.wake_claimed=0;
}
void app_control_set_wake_guard(int (*guard)(uint64_t token)) {
    pthread_mutex_lock(&control.lock);
    atomic_store(&wake_guard,guard);clear_wake_locked();
    pthread_mutex_unlock(&control.lock);
}
/* Called with control.lock; guard has an atomic-only, nonblocking contract. */
static int wake_allowed_locked(const DeviceProductAction *action,int phase) {
    uint64_t id=0;WakeGuard guard=atomic_load(&wake_guard);
    if(!action || action->type!=DEVICE_ACTION_WAKE_AI ||
       !memchr(action->reason,0,sizeof(action->reason)) ||
       strlen(action->reason)!=20 || strncmp(action->reason,"@w1:",4) ||
       device_scope_hex(action->reason+4,&id) || !id || id!=control.wake_id ||
       !control.started || control.stop || !control.ready || !guard ||
       !guard(control.wake_token))return 0;
    if(phase==DEVICE_WAKE_CONTINUE)return control.wake_claimed;
    if(phase!=DEVICE_WAKE_CHECK&&phase!=DEVICE_WAKE_CLAIM)return 0;
    uint64_t now=control_millis();
    if(control.wake_claimed || !now || !control.wake_at_ms || now<control.wake_at_ms ||
       now-control.wake_at_ms>WAKE_MAX_AGE_MS)return 0;
    if(phase==DEVICE_WAKE_CLAIM)control.wake_claimed=1;
    return 1;
}
int device_product_wake_check(const DeviceProductAction *action,int phase) {
    pthread_mutex_lock(&control.lock);
    int allowed=wake_allowed_locked(action,phase);
    pthread_mutex_unlock(&control.lock);return allowed;
}
int device_product_ai_start_scope(const DeviceActionScope *scope,int phase) {
    if(!device_action_scope_valid(scope) || scope->kind!=DEVICE_BUSINESS_AI || scope->pending)return 0;
    pthread_mutex_lock(&control.lock);
    int allowed=0;
    if(phase==DEVICE_AI_START_BEGIN) {
        if(control.started && !control.stop && control.ready) {
            control.ai_start_scope=*scope;control.ai_start_active=1;
            control.ai_start_cancelled=control.ai_start_committed=0;allowed=1;
        }
    } else if(control.ai_start_active && device_action_scope_equal(scope,&control.ai_start_scope)) {
        if(phase==DEVICE_AI_START_CHECK)
            allowed=control.started && !control.stop && control.ready && !control.ai_start_cancelled;
        else if(phase==DEVICE_AI_START_COMMIT) {
            allowed=control.started && !control.stop && control.ready &&
                !control.ai_start_cancelled && !control.ai_start_committed;
            if(allowed)control.ai_start_committed=1;
        } else if(phase==DEVICE_AI_START_END) {
            control.ai_start_active=control.ai_start_cancelled=control.ai_start_committed=0;
            memset(&control.ai_start_scope,0,sizeof(control.ai_start_scope));allowed=1;
        }
    }
    pthread_mutex_unlock(&control.lock);return allowed;
}
/* Queueing a matching stop revokes an in-flight token result immediately.
 * This is bookkeeping only: SDK/arbiter work stays on its existing owner. */
static int cancel_ai_start_locked(const DeviceProductAction *action,const DeviceActionScope *scope,int scoped) {
    if(!control.ai_start_active || control.ai_start_committed ||
       (action->type!=DEVICE_ACTION_HANGUP && action->type!=DEVICE_ACTION_CANCEL && action->type!=DEVICE_ACTION_EXIT))return 0;
    if(scoped && !device_action_scope_equal(scope,&control.ai_start_scope))return 0;
    control.ai_start_cancelled=1;clear_wake_locked();
    /* Repeated taps while token HTTP is pending belong to this startup intent.
     * They must not reopen AI after its scoped stop was accepted. */
    unsigned kept=0;
    for(unsigned i=0;i<control.count;++i) {
        unsigned source=(control.head+i)%ACTION_CAPACITY;
        DeviceProductAction *queued=&control.queue[source];
        if(queued->type==DEVICE_ACTION_START_AI || queued->type==DEVICE_ACTION_WAKE_AI ||
           (queued->type==DEVICE_ACTION_RAW_COMMAND && !strcmp(queued->raw_command,"aicall"))) {
            control_erase(queued,sizeof(*queued));control.queued_at_ms[source]=0;continue;
        }
        unsigned destination=(control.head+kept++)%ACTION_CAPACITY;
        if(destination!=source) {
            control.queue[destination]=*queued;control.queued_at_ms[destination]=control.queued_at_ms[source];
            control_erase(queued,sizeof(*queued));control.queued_at_ms[source]=0;
        }
    }
    control.count=kept;return 1;
}
int app_control_submit_wake(uint64_t token) {
    if(!token)return -EINVAL;
    pthread_mutex_lock(&control.lock);
    int rc=0;uint64_t now=control_millis();WakeGuard guard=atomic_load(&wake_guard);
    if(!control.started||control.stop)rc=-ESHUTDOWN;
    else if(!control.ready)rc=-ENETDOWN;
    else if(!guard||!guard(token))rc=-ECANCELED;
    else if(!now)rc=-EIO;
    else if(control.wake_id&&guard(control.wake_token)&&now>=control.wake_at_ms&&
            now-control.wake_at_ms<=WAKE_MAX_AGE_MS)rc=-EALREADY;
    else if(control.count==ACTION_CAPACITY)rc=-EAGAIN;
    else {
        if(!++control.wake_serial)++control.wake_serial;
        control.wake_id=control.wake_serial;control.wake_token=token;
        control.wake_at_ms=now;control.wake_claimed=0;
        unsigned slot=(control.head+control.count)%ACTION_CAPACITY;
        DeviceProductAction action={.type=DEVICE_ACTION_WAKE_AI};
        snprintf(action.reason,sizeof(action.reason),"@w1:%016llx",(unsigned long long)control.wake_id);
        control.queue[slot]=action;control.queued_at_ms[slot]=now;++control.count;
        pthread_cond_signal(&control.wake);
    }
    pthread_mutex_unlock(&control.lock);return rc;
}
/* Preserve unrelated FIFO actions while cancelling every queued microphone
 * lease renewal. An UP has its own slot and can never be rejected as full. */
static int release_action(const DeviceProductAction *action) {
    switch(action->type) {
    case DEVICE_ACTION_REJECT: case DEVICE_ACTION_HANGUP: case DEVICE_ACTION_CANCEL:
    case DEVICE_ACTION_ROOM_PTT_UP: case DEVICE_ACTION_INTERRUPT_AI: case DEVICE_ACTION_EXIT:
        return 1;
    case DEVICE_ACTION_RAW_COMMAND:
        return !strcmp(action->raw_command,"interrupt") ||
            !strcmp(action->raw_command,"room leave") || !strcmp(action->raw_command,"room ptt up") ||
            !strcmp(action->raw_command,"room view off");
    default: return 0;
    }
}
static void discard_pending_locked(int starts) {
    unsigned kept=0;
    for(unsigned offset=0;offset<control.count;++offset) {
        unsigned source=(control.head+offset)%ACTION_CAPACITY;
        if(starts ? !release_action(&control.queue[source]) :
                    control.queue[source].type==DEVICE_ACTION_ROOM_PTT_DOWN) {
            control_erase(&control.queue[source],sizeof(control.queue[source]));
            control.queued_at_ms[source]=0;
            continue;
        }
        unsigned destination=(control.head+kept++)%ACTION_CAPACITY;
        if(destination!=source) {
            control.queue[destination]=control.queue[source];
            control.queued_at_ms[destination]=control.queued_at_ms[source];
            control_erase(&control.queue[source],sizeof(control.queue[source]));
            control.queued_at_ms[source]=0;
        }
    }
    control.count=kept;
}
void app_control_set_ready(int ready) {
    pthread_mutex_lock(&control.lock);
    control.ready=!!ready;
    if(!control.ready) { discard_pending_locked(1);clear_wake_locked();control.ai_start_cancelled=1; }
    pthread_mutex_unlock(&control.lock);
}
void app_control_set_exit_handler(void (*callback)(void)) {
    pthread_mutex_lock(&control.lock);
    control.exit_handler=callback;
    pthread_mutex_unlock(&control.lock);
}

int app_control_submit(const DeviceProductAction *action) {
    if (!action || action->type <= DEVICE_ACTION_NONE ||
        (action->type > DEVICE_ACTION_INTERRUPT_AI && action->type != DEVICE_ACTION_VISION_ALARM) ||
        !memchr(action->target,0,sizeof(action->target)) ||
        !memchr(action->call_type,0,sizeof(action->call_type)) ||
        !memchr(action->reason,0,sizeof(action->reason)) ||
        !memchr(action->raw_command,0,sizeof(action->raw_command))) return -EINVAL;
    DeviceActionScope scope;
    int scoped=device_action_scope_unpack(action,&scope);if(scoped<0)return -EINVAL;
    int rc = 0;
    void (*exit_handler)(void)=NULL;
    pthread_mutex_lock(&control.lock);
    if (!control.started || control.stop) rc = -ESHUTDOWN;
    else if (action->type==DEVICE_ACTION_EXIT && control.exit_handler) {cancel_ai_start_locked(action,&scope,scoped);exit_handler=control.exit_handler;}
    else if(!control.ready && !release_action(action)) rc=-ENETDOWN;
    else if(action->type==DEVICE_ACTION_ROOM_PTT_UP) {
        discard_pending_locked(0);
        control.ptt_up_pending=1;
        pthread_cond_signal(&control.wake);
    }
    else {
        unsigned destination=(control.head+control.count)%ACTION_CAPACITY;
        int replace=0;
        uint64_t now=control_millis();
        if(action->type==DEVICE_ACTION_ROOM_PTT_DOWN) {
            for(unsigned i=0;i<control.count;++i) {
                unsigned slot=(control.head+i)%ACTION_CAPACITY;
                if(control.queue[slot].type==DEVICE_ACTION_ROOM_PTT_DOWN) {
                    destination=slot; replace=1; break;
                }
            }
        }
        int cancelled_start=cancel_ai_start_locked(action,&scope,scoped);
        if(cancelled_start && !replace)destination=(control.head+control.count)%ACTION_CAPACITY;
        if(action->type==DEVICE_ACTION_ROOM_PTT_DOWN && !now) rc=-EIO;
        else if(!replace && control.count==ACTION_CAPACITY) rc=cancelled_start?0:-EAGAIN;
        else {
            control.queue[destination]=*action;
            control.queued_at_ms[destination]=now;
            if(!replace) ++control.count;
            pthread_cond_signal(&control.wake);
        }
    }
    pthread_mutex_unlock(&control.lock);
    if(exit_handler) exit_handler();
    return rc;
}
void app_control_clear_actions(void) {
    pthread_mutex_lock(&control.lock);
    control_erase(control.queue, sizeof(control.queue));
    memset(control.queued_at_ms,0,sizeof(control.queued_at_ms));
    control.ptt_up_pending=0;
    clear_wake_locked();
    control.ai_start_active=control.ai_start_cancelled=control.ai_start_committed=0;
    memset(&control.ai_start_scope,0,sizeof(control.ai_start_scope));
    control.head = control.count = 0;
    pthread_mutex_unlock(&control.lock);
}

static int send_all(int fd, const char *s, size_t n) {
    while (n) {
        ssize_t sent = send(fd, s, n, MSG_NOSIGNAL);
        if (sent < 0 && errno == EINTR) continue;
        if (sent <= 0) return -1;
        s += sent; n -= (size_t)sent;
    }
    return 0;
}

static int parse_index(const char *s, int *value) {
    char *end;
    errno = 0;
    long n = strtol(s, &end, 10);
    if (errno || !s[0] || *end || n < 0 || n > INT_MAX) return -1;
    *value = (int)n;
    return 0;
}

static int parse_action(char *line, DeviceProductAction *action) {
    memset(action, 0, sizeof(*action));
    char cmd[32], argument[32], type[16], extra[2];
    int count = sscanf(line, "%31s %31s %15s %1s", cmd, argument, type, extra);
    if (count < 1) return -1;
    if (count == 1) {
        if (!strcmp(cmd, "ai")) action->type = DEVICE_ACTION_START_AI;
        else if (!strcmp(cmd, "accept")) action->type = DEVICE_ACTION_ACCEPT;
        else if (!strcmp(cmd, "reject")) action->type = DEVICE_ACTION_REJECT;
        else if (!strcmp(cmd, "hangup")) action->type = DEVICE_ACTION_HANGUP;
        else if (!strcmp(cmd, "cancel")) action->type = DEVICE_ACTION_CANCEL;
        else if (!strcmp(cmd, "exit")) action->type = DEVICE_ACTION_EXIT;
        else if (!strcmp(cmd, "interrupt") || !strcmp(cmd, "contacts") || !strcmp(cmd, "wxcontacts")) {
            action->type = DEVICE_ACTION_RAW_COMMAND;
            snprintf(action->raw_command, sizeof(action->raw_command), "%s", cmd);
        } else return -1;
        return 0;
    }
    if ((strcmp(cmd, "call") && strcmp(cmd, "wxcall")) || count != 3 ||
        parse_index(argument, &action->index) ||
        (strcmp(type, "audio") && strcmp(type, "video"))) return -1;
    action->type = !strcmp(cmd, "wxcall") ? DEVICE_ACTION_DIAL_WX_INDEX : DEVICE_ACTION_DIAL_CONTACT_INDEX;
    snprintf(action->call_type, sizeof(action->call_type), "%s", type);
    return 0;
}

static void respond(int fd, char *line) {
    cJSON *root = cJSON_CreateObject();
    if (!root) return;
    LocalHandler local=atomic_load_explicit(&local_handler,memory_order_acquire);
    int locally_handled=strcmp(line,"status") && local && local(line,root);
    if(locally_handled) {
        /* Product handler has already filled the reply; no SDK queue access. */
    } else if (!strcmp(line, "status")) {
        DeviceProductEvent event;
        uint64_t count, dropped;
        unsigned queued;
        int domain, code, ready;
        pthread_mutex_lock(&control.lock);
        event = control.last; count = control.event_count;
        dropped = __atomic_load_n(&control.dropped_events, __ATOMIC_RELAXED); queued = control.count + (unsigned)control.ptt_up_pending;
        domain = control.recovery_domain; code = control.recovery_code;
        ready=control.ready;
        pthread_mutex_unlock(&control.lock);
        cJSON_AddBoolToObject(root, "process_running", 1);
        cJSON_AddBoolToObject(root, "commands_ready", ready);
        cJSON_AddNumberToObject(root, "pid", getpid());
        cJSON_AddNumberToObject(root, "queued_actions", queued);
        cJSON_AddNumberToObject(root, "event_count", (double)count);
        cJSON_AddNumberToObject(root, "dropped_events", (double)dropped);
        cJSON_AddNumberToObject(root, "last_event", event.type);
        cJSON_AddNumberToObject(root, "business", event.business);
        cJSON_AddNumberToObject(root, "generation", (double)event.generation);
        cJSON_AddNumberToObject(root, "event_code", event.code);
        cJSON_AddNumberToObject(root, "recovery_domain", domain);
        cJSON_AddNumberToObject(root, "recovery_code", code);
        StatusWriter writer=atomic_load_explicit(&status_writer,memory_order_acquire);
        if(writer)writer(root);
    } else {
        DeviceProductAction action;
        const char *error = NULL;
        if (parse_action(line, &action)) error = "invalid_command";
        else {
            int rc=app_control_submit(&action);
            if(rc) error=rc==-EAGAIN?"queue_full":rc==-ESHUTDOWN?"service_stopping":rc==-ENETDOWN?"service_offline":"invalid_command";
        }
        cJSON_AddBoolToObject(root, "accepted", error == NULL);
        cJSON_AddStringToObject(root, error ? "error" : "state", error ? error : "queued");
        control_erase(&action,sizeof(action));
    }
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json) { send_all(fd, json, strlen(json)); send_all(fd, "\n", 1); free(json); }
}

static void *serve(void *unused) {
    (void)unused;
    for (;;) {
        pthread_mutex_lock(&control.lock);
        int stopping = control.stop;
        pthread_mutex_unlock(&control.lock);
        if (stopping) break;
        struct pollfd pfd = {control.listening, POLLIN, 0};
        if (poll(&pfd, 1, 200) <= 0) continue;
        int fd = accept4(control.listening, NULL, NULL, SOCK_CLOEXEC);
        if (fd < 0) continue;
        struct ucred peer;
        socklen_t size = sizeof(peer);
        if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) || peer.uid != geteuid()) { close(fd); continue; }
        struct timeval timeout = {1, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        char line[128];
        size_t used = 0;
        int complete = 0;
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        int64_t deadline = (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000 + 1000;
        /* One bounded command per connection. No shell execution or raw SDK API. */
        while (used < sizeof(line) - 1) {
            clock_gettime(CLOCK_MONOTONIC, &now);
            int64_t remaining = deadline - ((int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000);
            if (remaining <= 0) break;
            struct pollfd client = {fd, POLLIN, 0};
            if (poll(&client, 1, (int)remaining) <= 0) break;
            ssize_t n = recv(fd, line + used, sizeof(line) - 1 - used, MSG_DONTWAIT);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
            if (n <= 0) break;
            if (memchr(line + used, 0, (size_t)n)) break;
            used += (size_t)n;
            char *newline = memchr(line, '\n', used);
            if (newline) {
                if (newline == line + used - 1) { *newline = 0; complete = 1; }
                break;
            }
        }
        if (complete) respond(fd, line);
        else {
            const char error[] = "{\"accepted\":false,\"error\":\"invalid_request\"}\n";
            send_all(fd, error, sizeof(error) - 1);
        }
        close(fd);
    }
    return NULL;
}

static int poll_action(void *ctx, DeviceProductAction *out, int timeout_ms) {
    (void)ctx;
    if(!out)return 0;
    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    if (timeout_ms < 0) timeout_ms = 0;
    deadline.tv_sec += timeout_ms / 1000;
    deadline.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L) { ++deadline.tv_sec; deadline.tv_nsec -= 1000000000L; }
    pthread_mutex_lock(&control.lock);
    int ready=0;
    while(!control.stop) {
        if(control.ptt_up_pending) {
            *out=(DeviceProductAction){.type=DEVICE_ACTION_ROOM_PTT_UP};
            control.ptt_up_pending=0; ready=1; break;
        }
        if(control.count) {
            uint64_t queued_at=control.queued_at_ms[control.head];
            *out=control.queue[control.head];
            control_erase(&control.queue[control.head],sizeof(control.queue[control.head]));
            control.queued_at_ms[control.head]=0;
            control.head=(control.head+1)%ACTION_CAPACITY; --control.count;
            uint64_t now=control_millis();
            if(out->type==DEVICE_ACTION_ROOM_PTT_DOWN &&
               (!now || !queued_at || now<queued_at || now-queued_at>PTT_DOWN_MAX_AGE_MS)) {
                control_erase(out,sizeof(*out));
                continue;
            }
            if(out->type==DEVICE_ACTION_WAKE_AI && !wake_allowed_locked(out,DEVICE_WAKE_CHECK)) {
                control_erase(out,sizeof(*out));continue;
            }
            ready=1; break;
        }
        int rc=pthread_cond_timedwait(&control.wake,&control.lock,&deadline);
        if(rc)break;
    }
    pthread_mutex_unlock(&control.lock);
    return ready;
}

static void notify(void *ctx, const DeviceProductEvent *event) {
    (void)ctx;
    if(!event) return;
    if (event_observer) event_observer(event);
    if (pthread_mutex_trylock(&control.lock)) {
        __atomic_add_fetch(&control.dropped_events, 1, __ATOMIC_RELAXED);
        return;
    }
    control.last = *event;
    ++control.event_count;
    pthread_mutex_unlock(&control.lock);
}
static void recovery(void *ctx, DeviceRecoveryDomain domain, int code, const char *detail) {
    (void)ctx; (void)detail;
    if (pthread_mutex_trylock(&control.lock)) return;
    control.recovery_domain = domain;
    control.recovery_code = code;
    pthread_mutex_unlock(&control.lock);
}

int app_control_start(const char *directory) {
    if(!directory || control.started) return -1;
    if (mkdir(directory, 0700) && errno != EEXIST) return -1;
    struct stat st;
    if (lstat(directory, &st) || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 077)) return -1;
    char lock_path[PATH_MAX];
    if (snprintf(lock_path, sizeof(lock_path), "%s/daemon.lock", directory) >= (int)sizeof(lock_path) ||
        snprintf(control.path, sizeof(control.path), "%s/control.sock", directory) >= (int)sizeof(control.path)) return -1;
    control.lockfd = open(lock_path, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (control.lockfd < 0 || flock(control.lockfd, LOCK_EX | LOCK_NB)) goto fail;
    if (!lstat(control.path, &st)) {
        if (!S_ISSOCK(st.st_mode) || st.st_uid != geteuid()) goto fail;
        if (unlink(control.path)) goto fail;
    } else if (errno != ENOENT) goto fail;
    control.listening = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (control.listening < 0) goto fail;
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    memcpy(addr.sun_path, control.path, strlen(control.path) + 1);
    if (bind(control.listening, (struct sockaddr *)&addr, sizeof(addr)) ||
        chmod(control.path, 0600) || listen(control.listening, 8)) goto fail;
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&control.wake, &attr);
    pthread_condattr_destroy(&attr);
    pthread_mutex_lock(&control.lock);
    control.stop=0; control.head=control.count=0;
    clear_wake_locked();
    control.ai_start_active=control.ai_start_cancelled=control.ai_start_committed=0;
    memset(&control.ai_start_scope,0,sizeof(control.ai_start_scope));
    control_erase(control.queue,sizeof(control.queue));
    memset(control.queued_at_ms,0,sizeof(control.queued_at_ms)); control.ptt_up_pending=0;
    control.started=1;
    pthread_mutex_unlock(&control.lock);
    if (pthread_create(&control.thread, NULL, serve, NULL)) {
        pthread_mutex_lock(&control.lock); control.started=0; control.stop=1; pthread_mutex_unlock(&control.lock);
        pthread_cond_destroy(&control.wake);
        goto fail;
    }
    return 0;
fail:
    if (control.listening >= 0) close(control.listening);
    if (control.lockfd >= 0) close(control.lockfd);
    control.listening = control.lockfd = -1;
    return -1;
}
void app_control_install(DeviceAdapterV1 *adapter) {
    adapter->product = (DeviceProductOps){NULL, poll_action, notify};
    adapter->recovery = (DeviceRecoveryOps){NULL, recovery};
}
void app_control_quiesce(void) {
    if (!control.started || control.listening < 0) return;
    pthread_mutex_lock(&control.lock);
    control.stop = 1;
    clear_wake_locked();
    control.ai_start_active=control.ai_start_cancelled=control.ai_start_committed=0;
    memset(&control.ai_start_scope,0,sizeof(control.ai_start_scope));
    control_erase(control.queue,sizeof(control.queue)); control.head=control.count=0;
    memset(control.queued_at_ms,0,sizeof(control.queued_at_ms)); control.ptt_up_pending=0;
    pthread_cond_broadcast(&control.wake);
    pthread_mutex_unlock(&control.lock);
    pthread_join(control.thread, NULL);
    close(control.listening);
    unlink(control.path);
    control.listening = -1;
}
void app_control_stop(void) {
    if (!control.started) return;
    app_control_quiesce();
    close(control.lockfd);
    pthread_cond_destroy(&control.wake);
    pthread_mutex_lock(&control.lock);
    control.lockfd=-1; control.started=0;
    pthread_mutex_unlock(&control.lock);
}

int app_control_client(const char *path, int argc, char **argv) {
    if (!argc) return 2;
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    if (strlen(path) >= sizeof(addr.sun_path)) return 2;
    strcpy(addr.sun_path, path);
    char request[128];
    size_t used = 0;
    for (int i = 0; i < argc; ++i) {
        if (strpbrk(argv[i], "\r\n") || strlen(argv[i]) + used + 2 >= sizeof(request)) return 2;
        if (i) request[used++] = ' ';
        memcpy(request + used, argv[i], strlen(argv[i]));
        used += strlen(argv[i]);
    }
    request[used++] = '\n';
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return 1;
    struct timeval timeout = {3, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) || send_all(fd, request, used)) {
        perror("control socket"); close(fd); return 1;
    }
    /* Recognition results may exceed the old 2 KiB status reply. This is a
     * separate root-only local socket bound, not the shared MQTT JSON limit. */
    const size_t capacity=256u*1024u;
    char *response=malloc(capacity);used=0;
    if(!response){close(fd);return 1;}
    int complete=0;
    while (used < capacity - 1) {
        ssize_t n = recv(fd, response + used, capacity - 1 - used, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        used += (size_t)n;
        if (memchr(response, '\n', used)){complete=1;break;}
    }
    close(fd); response[used] = 0;
    if (!used || !complete){free(response);return 1;}
    cJSON *json = cJSON_Parse(response);
    if (!json){free(response);return 1;}
    fputs(response, stdout);free(response);
    const cJSON *accepted = cJSON_GetObjectItemCaseSensitive(json, "accepted");
    int is_status = argc == 1 && !strcmp(argv[0], "status");
    const cJSON *running = cJSON_GetObjectItemCaseSensitive(json, "process_running");
    int rc = (is_status ? cJSON_IsTrue(running) : cJSON_IsTrue(accepted)) ? 0 : 1;
    cJSON_Delete(json);
    return rc;
}
