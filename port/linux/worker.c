// SPDX-License-Identifier: MIT
#include "xiaotai/port/worker.h"
#include "priority.h"
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>

__thread unsigned xt_linux_priority = XT_WORKER_NORMAL;

struct xt_worker {
    pthread_t thread;
    void (*entry)(void *);
    void *arg;
    xt_worker_priority_t priority;
};

static void *run(void *ctx)
{
    xt_worker_t *w = ctx;
    xt_linux_priority = w->priority;
    (void)xt_linux_prioritize(xt_linux_priority);
    w->entry(w->arg);
    return NULL;
}

int xt_worker_start(xt_worker_t **out, void (*entry)(void *), void *arg, size_t stack,
                    xt_worker_priority_t priority)
{
    if (!out || *out || !entry) return -EINVAL;
    if (priority != XT_WORKER_BACKGROUND && priority != XT_WORKER_NORMAL &&
        priority != XT_WORKER_HIGH && priority != XT_WORKER_HIGHEST) return -EINVAL;
    xt_worker_t *w = calloc(1, sizeof(*w));
    if (!w) return -ENOMEM;
    w->entry = entry;
    w->arg = arg;
    w->priority = priority;
    pthread_attr_t attr;
    int rc = pthread_attr_init(&attr);
    if (!rc) {
        if (stack) rc = pthread_attr_setstacksize(&attr, stack);
        if (!rc) rc = pthread_create(&w->thread, &attr, run, w);
        pthread_attr_destroy(&attr);
    }
    if (rc) { free(w); return -rc; }
    *out = w;
    return 0;
}

void xt_worker_join(xt_worker_t **worker)
{
    if (!worker || !*worker) return;
    xt_worker_t *w = *worker;
    if (pthread_join(w->thread, NULL) != 0) abort(); /* never free a live worker's data */
    free(w);
    *worker = NULL;
}
