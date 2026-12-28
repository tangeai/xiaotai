// SPDX-License-Identifier: MIT
/* The framework owner never performs HTTP. The worker borrows the cloud
 * session only to open a request and owns the detached reply until joined. */
#include "sound_results.h"
#include "local.h"
#include "xiaotai/identity.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/atomic.h"
#include <string.h>

/* Reserve a session borrow BEFORE creating the task. A seal racing
 * admission either wins first or observes BUSY up to and including close.
 * The owner alone reaps work.reply. Lifecycle callers only touch atomics. */
enum { BORROWED = 1, SEALED = 2 };
static atomic_uint gate = SEALED;
/* Owner initializes once, before opening admission. A pause may finish
 * after the owner has reaped a reply, so the signals outlive all jobs. */
static atomic_bool signals_ready;
static xiaotai_signal_t cancel_returned, completed;
static struct {
    xiaotai_cloud_service_session *session;
    sound_reply_t reply;
    _Atomic(xiaotai_cloud_recognition_request *) handle;
    atomic_bool done, cancel, cancel_sent;
    atomic_uint canceling;
    bool busy;
} work;

/* A stop can race publication or be repeated by consent and playback
 * teardown. Publish the intent first and notify a live request only once. */
static void cancel_once(xiaotai_cloud_recognition_request *r)
{
    if (r && !atomic_exchange(&work.cancel_sent, true))
        (void)xiaotai_cloud_recognition_cancel(r, work.reply.query.id);
}

static void run(void *unused)
{
    (void)unused;
    sound_reply_t *p = &work.reply;
    const xiaotai_cloud_recognition_query *q = &p->query;
    xiaotai_cloud_recognition_request *r = NULL;
    xiaotai_err_t rc = XIAOTAI_ERR_INVALID_STATE;
    if (!atomic_load(&work.cancel) && xiaotai_identity_generation() == q->id.epoch)
        rc = xiaotai_cloud_recognition_open(work.session, q, &r);
    if (!rc) {
        atomic_store(&work.handle, r);
        if (atomic_load(&work.cancel) || xiaotai_identity_generation() != q->id.epoch) cancel_once(r);
        rc = xiaotai_cloud_recognition_execute(r, p->pcm.data, p->pcm.size, 15000);
        /* Unpublish before reading or destroying the request. If the owner
         * has already observed this handle, let its cancel finish first. */
        atomic_store(&work.handle, NULL);
        while (atomic_load(&work.canceling))
            (void)xiaotai_signal_take(&cancel_returned, XIAOTAI_WAIT_FOREVER);
        xiaotai_err_t status = xiaotai_cloud_recognition_read(r, &p->info);
        if (!rc) rc = status ? status : p->info.error;
        if (!rc && !atomic_load(&work.cancel)) {
            if (q->op == XIAOTAI_RECOGNITION_SPEECH)
                rc = xiaotai_cloud_recognition_take_audio(r, &p->wav.data, &p->wav.size);
            else if (q->op != XIAOTAI_RECOGNITION_CONFIG)
                rc = sound_read_rows(r, p->info.result_count, &p->rows);
        }
        xiaotai_err_t closed = xiaotai_cloud_recognition_close(&r);
        if (!rc) rc = closed;
    }
    p->rc = rc;
    work.session = NULL;
    atomic_store(&work.done, true);
    atomic_fetch_and(&gate, ~(unsigned)BORROWED);
    xiaotai_signal_give(&completed);
    xiaotai_task_exit();
}

xiaotai_err_t sound_worker_start(xiaotai_cloud_service_session *session,
                                 const xiaotai_cloud_recognition_query *query, unsigned slot, sound_bytes_t *pcm)
{
    if (work.busy) return XIAOTAI_ERR_BUSY;
    if (!session || !query || !query->id.serial || !query->id.epoch) return XIAOTAI_ERR_INVALID_ARG;
    if (!atomic_load(&signals_ready)) {
        xiaotai_err_t err = xiaotai_signal_init(&cancel_returned);
        if (err) return err;
        err = xiaotai_signal_init(&completed);
        if (err) {
            xiaotai_signal_deinit(&cancel_returned);
            return err;
        }
        atomic_store(&signals_ready, true);
    }
    work.reply = (sound_reply_t){.query = *query, .slot = slot};
    if (pcm) work.reply.pcm = *pcm;
    work.session = session;
    atomic_store(&work.done, false);
    atomic_store(&work.cancel, false);
    atomic_store(&work.cancel_sent, false);
    const xiaotai_task_config_t cfg = {.name = "live_sound",
                                       .entry = run,
                                       .stack_bytes = 65536,
                                       .stack = XIAOTAI_MEM_BULK,
                                       .priority = 3,
                                       .core = XIAOTAI_CORE_ANY};
    xiaotai_task_t task;
    unsigned expected = 0;
    xiaotai_err_t rc = XIAOTAI_ERR_INVALID_STATE;
    if (atomic_compare_exchange_strong(&gate, &expected, BORROWED)) {
        rc = xiaotai_task_create(&cfg, &task);
        if (rc) atomic_fetch_and(&gate, ~(unsigned)BORROWED);
    }
    if (rc) {
        work.session = NULL;
        memset(&work.reply, 0, sizeof work.reply);
        return rc;
    }
    if (pcm) *pcm = (sound_bytes_t){0};
    work.busy = true;
    return XIAOTAI_OK;
}

static void cancel_request(void)
{
    atomic_store(&work.cancel, true);
    atomic_fetch_add(&work.canceling, 1U);
    cancel_once(atomic_load(&work.handle));
    if (atomic_fetch_sub(&work.canceling, 1U) == 1U && atomic_load(&signals_ready))
        xiaotai_signal_give(&cancel_returned);
}

void sound_worker_cancel(void)
{
    if (work.busy) cancel_request();
}

void live_local_sound_pause(void)
{
    /* May overlap a consent change on the owner. Even an already closed
     * reply is stale once the authenticated session has gone away. */
    atomic_fetch_or(&gate, SEALED);
    cancel_request();
}

bool live_local_sound_idle(void)
{
    return !(atomic_load(&gate) & BORROWED);
}

void live_local_sound_resume(void)
{
    unsigned expected = SEALED;
    (void)atomic_compare_exchange_strong(&gate, &expected, 0);
}

bool sound_worker_take(sound_reply_t *out)
{
    if (!work.busy || !live_local_sound_idle() || !atomic_load(&work.done)) return false;
    *out = work.reply;
    out->canceled = atomic_load(&work.cancel) || (atomic_load(&gate) & SEALED);
    memset(&work.reply, 0, sizeof work.reply);
    work.busy = false;
    work.session = NULL;
    return true;
}

void sound_reply_dispose(sound_reply_t *p)
{
    sound_free_rows(p->rows);
    sound_free_bytes(&p->pcm);
    sound_free_bytes(&p->wav);
    xiaotai_identity_wipe(p, sizeof *p);
}

void sound_worker_shutdown(void)
{
    live_local_sound_pause();
    if (!work.busy) return;
    sound_reply_t reply;
    while (!sound_worker_take(&reply))
        (void)xiaotai_signal_take(&completed, XIAOTAI_WAIT_FOREVER);
    sound_reply_dispose(&reply);
}
