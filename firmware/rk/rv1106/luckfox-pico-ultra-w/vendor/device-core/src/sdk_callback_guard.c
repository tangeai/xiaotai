#include "sdk_callback_guard.h"

#include <string.h>
#include <stdio.h>

static void _task_finished_locked(SdkCallbackGuard *guard) {
    if (guard->pending > 0) guard->pending--;
    if (guard->active == 0 && guard->pending == 0)
        pthread_cond_broadcast(&guard->idle);
}

static void *_deferred_worker(void *opaque) {
    SdkCallbackGuard *guard = opaque;
    pthread_mutex_lock(&guard->lock);
    for (;;) {
        /* Stopping must still allow active callbacks to release this mutex.
         * Never spin with the lock held when a late callback overlaps stop. */
        while (guard->active != 0 || (!guard->stopping &&
               guard->queue_count == 0 && guard->disconnect_count == 0))
            pthread_cond_wait(&guard->idle, &guard->lock);
        if (guard->stopping && guard->queue_count == 0 &&
            guard->disconnect_count == 0) break;

        if (guard->disconnect_count) {
            size_t index=0;
            while (index<SDK_DISCONNECT_OWNER_CAPACITY &&
                   guard->disconnects[index].state!=1) ++index;
            if (index<SDK_DISCONNECT_OWNER_CAPACITY) {
                SdkDisconnectOwner owner=guard->disconnects[index];
                guard->disconnects[index].state=2;
                pthread_mutex_unlock(&guard->lock);
                if (!owner.sdk_completed) {
                    if (owner.action)
                        owner.action(owner.context,owner.conn,owner.owner_generation);
                    else
                        TiRtcDisconnect(owner.conn);
                }
                pthread_mutex_lock(&guard->lock);
                /* A completed old address may be queued again as a new SDK
                 * allocation. The slot/serial owns this precise close only. */
                if (guard->disconnects[index].serial==owner.serial) {
                    memset(&guard->disconnects[index],0,sizeof(guard->disconnects[index]));
                    guard->disconnect_count--;
                }
                _task_finished_locked(guard);
                continue;
            }
        }

        SdkDeferredTask task = guard->queue[guard->queue_head];
        guard->queue_head =
            (guard->queue_head + 1) % SDK_CALLBACK_QUEUE_CAPACITY;
        guard->queue_count--;
        pthread_mutex_unlock(&guard->lock);
        if (task.copy_action)
            task.copy_action(task.arg, task.data, task.length);
        else
            task.action(task.arg);
        pthread_mutex_lock(&guard->lock);
        _task_finished_locked(guard);
    }
    pthread_mutex_unlock(&guard->lock);
    return NULL;
}

int sdk_callback_guard_start(SdkCallbackGuard *guard) {
    if (!guard) return -1;
    pthread_mutex_lock(&guard->lock);
    if (guard->worker_started) {
        int ready = !guard->stopping;
        pthread_mutex_unlock(&guard->lock);
        return ready ? 0 : -1;
    }
    guard->stopping = 0;
    guard->queue_head = 0;
    guard->queue_tail = 0;
    guard->queue_count = 0;
    guard->pending = 0;
    guard->disconnect_serial = 0;
    guard->disconnect_count = 0;
    memset(guard->disconnects,0,sizeof(guard->disconnects));
    int rc = pthread_create(&guard->worker, NULL, _deferred_worker, guard);
    if (rc == 0) guard->worker_started = 1;
    pthread_mutex_unlock(&guard->lock);
    return rc == 0 ? 0 : -1;
}

void sdk_callback_guard_stop(SdkCallbackGuard *guard) {
    if (!guard) return;
    sdk_callback_wait_all(guard);

    pthread_mutex_lock(&guard->lock);
    if (!guard->worker_started) {
        pthread_mutex_unlock(&guard->lock);
        return;
    }
    guard->stopping = 1;
    pthread_t worker = guard->worker;
    pthread_cond_broadcast(&guard->idle);
    pthread_mutex_unlock(&guard->lock);

    if (!pthread_equal(pthread_self(), worker)) pthread_join(worker, NULL);

    pthread_mutex_lock(&guard->lock);
    guard->worker_started = 0;
    guard->stopping = 0;
    guard->queue_head = 0;
    guard->queue_tail = 0;
    guard->queue_count = 0;
    guard->disconnect_count = 0;
    memset(guard->disconnects,0,sizeof(guard->disconnects));
    pthread_mutex_unlock(&guard->lock);
}

void sdk_callback_enter(SdkCallbackGuard *guard) {
    pthread_mutex_lock(&guard->lock);
    guard->active++;
    pthread_mutex_unlock(&guard->lock);
}

void sdk_callback_leave(SdkCallbackGuard *guard) {
    pthread_mutex_lock(&guard->lock);
    if (guard->active > 0) guard->active--;
    if (guard->active == 0) pthread_cond_broadcast(&guard->idle);
    pthread_mutex_unlock(&guard->lock);
}

void sdk_callback_wait_idle(SdkCallbackGuard *guard) {
    pthread_mutex_lock(&guard->lock);
    while (guard->active != 0)
        pthread_cond_wait(&guard->idle, &guard->lock);
    pthread_mutex_unlock(&guard->lock);
}

void sdk_callback_wait_all(SdkCallbackGuard *guard) {
    pthread_mutex_lock(&guard->lock);
    while (guard->active != 0 || guard->pending != 0)
        pthread_cond_wait(&guard->idle, &guard->lock);
    pthread_mutex_unlock(&guard->lock);
}

int sdk_defer_action(SdkCallbackGuard *guard, sdk_deferred_action action, void *arg) {
    if (!guard || !action) return -1;
    pthread_mutex_lock(&guard->lock);
    if (!guard->worker_started || guard->stopping ||
        guard->queue_count == SDK_CALLBACK_QUEUE_CAPACITY) {
        pthread_mutex_unlock(&guard->lock);
        return -1;
    }
    guard->queue[guard->queue_tail] = (SdkDeferredTask){
        .action = action,
        .arg = arg,
    };
    guard->queue_tail =
        (guard->queue_tail + 1) % SDK_CALLBACK_QUEUE_CAPACITY;
    guard->queue_count++;
    guard->pending++;
    pthread_cond_broadcast(&guard->idle);
    pthread_mutex_unlock(&guard->lock);
    return 0;
}

int sdk_defer_copy_action(SdkCallbackGuard *guard,
                          sdk_deferred_copy_action action, void *context,
                          const void *data, size_t length) {
    if (!guard || !action || (!data && length) ||
        length > SDK_CALLBACK_COPY_CAPACITY)
        return -1;

    pthread_mutex_lock(&guard->lock);
    if (!guard->worker_started || guard->stopping ||
        guard->queue_count == SDK_CALLBACK_QUEUE_CAPACITY) {
        pthread_mutex_unlock(&guard->lock);
        return -1;
    }
    SdkDeferredTask *task = &guard->queue[guard->queue_tail];
    task->action = NULL;
    task->copy_action = action;
    task->arg = context;
    task->length = length;
    if (length) memcpy(task->data, data, length);
    guard->queue_tail =
        (guard->queue_tail + 1) % SDK_CALLBACK_QUEUE_CAPACITY;
    guard->queue_count++;
    guard->pending++;
    pthread_cond_broadcast(&guard->idle);
    pthread_mutex_unlock(&guard->lock);
    return 0;
}

int sdk_defer_disconnect_owned(SdkCallbackGuard *guard,tirtc_conn_t hconn,
                               uint64_t owner_generation,
                               sdk_owned_disconnect_action action,void *context) {
    if (!hconn) return 0;
    if (!guard) return -1;
    pthread_mutex_lock(&guard->lock);
    if (!guard->worker_started || guard->stopping) {
        pthread_mutex_unlock(&guard->lock);
        return -1;
    }
    size_t free_index=SDK_DISCONNECT_OWNER_CAPACITY;
    for (size_t i=0;i<SDK_DISCONNECT_OWNER_CAPACITY;++i) {
        SdkDisconnectOwner *owner=&guard->disconnects[i];
        if (owner->state && owner->conn==hconn && !owner->sdk_completed) {
            /* A live handle has one disposal owner, including duplicate SDK
             * notifications while its first close is pending or in flight. */
            pthread_mutex_unlock(&guard->lock);
            return 0;
        }
        if (!owner->state && free_index==SDK_DISCONNECT_OWNER_CAPACITY) free_index=i;
    }
    if (free_index==SDK_DISCONNECT_OWNER_CAPACITY) {
        /* Would exceed the configured SDK allocation bound. Never overwrite
         * an existing owner or allocate an unbounded emergency queue. */
        pthread_mutex_unlock(&guard->lock);
        fprintf(stderr,"TiRTC disconnect ownership limit exceeded (SDK max=%d, owner slots=%d); new handle NOT retained\n",
                TIRTC_REFERENCE_MAX_CONNECTIONS,SDK_DISCONNECT_OWNER_CAPACITY);
        return -1;
    }
    if (++guard->disconnect_serial==0) ++guard->disconnect_serial;
    guard->disconnects[free_index]=(SdkDisconnectOwner){
        .conn=hconn,.serial=guard->disconnect_serial,.owner_generation=owner_generation,
        .action=action,.context=context,.state=1};
    guard->disconnect_count++;
    guard->pending++;
    pthread_cond_broadcast(&guard->idle);
    pthread_mutex_unlock(&guard->lock);
    return 0;
}

int sdk_defer_disconnect(SdkCallbackGuard *guard,tirtc_conn_t hconn) {
    return sdk_defer_disconnect_owned(guard,hconn,0,NULL,NULL);
}

void sdk_callback_disconnect_completed(SdkCallbackGuard *guard,tirtc_conn_t hconn) {
    if (!guard || !hconn) return;
    pthread_mutex_lock(&guard->lock);
    for (size_t i=0;i<SDK_DISCONNECT_OWNER_CAPACITY;++i) {
        SdkDisconnectOwner *owner=&guard->disconnects[i];
        if (owner->state && owner->conn==hconn) {
            if (owner->state==1) {
                /* No worker has taken this job, so there is no call stack to
                 * retain. Immediately release both slot and wait_all debt. */
                memset(owner,0,sizeof(*owner));
                guard->disconnect_count--;
                _task_finished_locked(guard);
            } else {
                owner->sdk_completed=1;
            }
        }
    }
    pthread_cond_broadcast(&guard->idle);
    pthread_mutex_unlock(&guard->lock);
}
