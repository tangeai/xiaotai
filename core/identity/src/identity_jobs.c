// SPDX-License-Identifier: MIT
#include "identity_internal.h"
#include "first_identity.h"
#include <string.h>
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#define IDENTITY_JOBS 4U

typedef struct {
    xiaotai_identity_apply_t kind;
    xiaotai_identity_done_fn_t done;
    void *ctx;
    xiaotai_identity_t *save;
    xiaotai_identity_settings_t settings;
    bool active, silent, exclusive, pending, finished;
} identity_job_t;

/* Serialize handovers to preserve KV queue order; neither the KV worker
 * nor the reload task takes this lock. The records lock covers only memory. */
static xiaotai_mutex_t s_handover, s_records;
static bool s_created;
static bool s_restart_erase;
/* A failed commit can leave readable entries in the backend cache.
 * Require a successful commit before trusting them on a later attempt. */
static bool s_commit_failed;
/* Owned by init or an exclusive job. A failed removal can be visible in
 * the cache before it is durable, so keep the expected pair until reload. */
static enum { CLEAN, PROBE, STAGING, PRIMARY, REMOVING, RECORD_WRITE } s_pending;
static xiaotai_identity_t s_expected;

static void clear_pending(void)
{
    s_pending = CLEAN;
    xiaotai_identity_wipe(&s_expected, sizeof s_expected);
}
/* A successful write whose verification failed is still a durable binding.
 * Keep its baseline separate from the published identity and from later
 * failed attempts. Cleared on verification, replacement, erase or reset. */
static xiaotai_identity_t s_unverified;
static identity_job_t *s_delivery;
static bool first_identity_equal(const xiaotai_identity_t *a, const xiaotai_identity_t *b);
static identity_job_t s_jobs[IDENTITY_JOBS];

static void records_lock(void) { (void)xiaotai_mutex_lock(&s_records, XIAOTAI_WAIT_FOREVER); }
static void records_unlock(void) { xiaotai_mutex_unlock(&s_records); }

/* Reset silences jobs but cannot take their recovery scratch away during
 * storage I/O. The last draining job wipes it before allowing re-init. */
static bool draining(void)
{
    for (size_t i = 0; i < IDENTITY_JOBS; ++i)
        if (s_jobs[i].active && s_jobs[i].silent && !s_jobs[i].finished) return true;
    return false;
}

xiaotai_err_t identity_jobs_init(void)
{
    if (s_created) {
        records_lock();
        bool busy = draining();
        records_unlock();
        return busy ? XIAOTAI_ERR_BUSY : XIAOTAI_OK;
    }
    xiaotai_err_t err = xiaotai_mutex_init(&s_handover);
    if (err != XIAOTAI_OK) return err;
    err = xiaotai_mutex_init(&s_records);
    if (err != XIAOTAI_OK) xiaotai_mutex_deinit(&s_handover);
    s_created = err == XIAOTAI_OK;
    return err;
}

void identity_jobs_silence(void)
{
    if (!s_created) return;
    records_lock();
    s_restart_erase = false;
    s_commit_failed = false;
    xiaotai_identity_wipe(&s_unverified, sizeof s_unverified);
    for (size_t i = 0; i < IDENTITY_JOBS; ++i) {
        if (s_jobs[i].active) s_jobs[i].silent = true;
    }
    if (!draining()) clear_pending();
    records_unlock();
}

static identity_job_t *reserve(xiaotai_identity_apply_t kind, bool exclusive,
                               xiaotai_identity_done_fn_t done, void *ctx)
{
    identity_job_t *free_slot = NULL;
    bool active = false;
    records_lock();
    if (s_restart_erase || !xiaotai_identity_ready()) {
        records_unlock();
        return NULL;
    }
    for (size_t i = 0; i < IDENTITY_JOBS; ++i) {
        identity_job_t *job = &s_jobs[i];
        if (!job->active) {
            if (!free_slot) free_slot = job;
        } else if (exclusive || job->exclusive || job->kind == XIAOTAI_IDENTITY_APPLY_RELOAD ||
                   (kind == XIAOTAI_IDENTITY_APPLY_SAVE && job->kind == XIAOTAI_IDENTITY_APPLY_SAVE)) {
            free_slot = NULL;
            break;
        } else active = true;
    }
    /* Only inspect pending after ruling out an owner writing it outside
     * this lock. A clean reload can still queue behind saves and erases. */
    if (free_slot && kind == XIAOTAI_IDENTITY_APPLY_RELOAD && s_pending != CLEAN) {
        if (active) free_slot = NULL;
        exclusive = true;
    }
    if (free_slot) *free_slot = (identity_job_t){.kind = kind, .done = done, .ctx = ctx,
                                               .settings = *xiaotai_identity_settings(), .pending = s_pending != CLEAN,
                                               .active = true, .exclusive = exclusive};
    records_unlock();
    return free_slot;
}

static void release(identity_job_t *job)
{
    records_lock();
    bool drain = job->silent && !job->finished;
    *job = (identity_job_t){.active = false};
    if (drain && !draining()) clear_pending();
    records_unlock();
}

static xiaotai_err_t finish(identity_job_t *job, xiaotai_err_t result, xiaotai_identity_t *loaded,
                            xiaotai_identity_state_t state, bool recovered)
{
    records_lock();
    const xiaotai_identity_apply_t kind = job->kind;
    const xiaotai_identity_done_fn_t done = job->silent ? NULL : job->done;
    void *ctx = job->ctx;
    if (!job->silent) {
        if (recovered && !result) {
            s_commit_failed = false;
            xiaotai_identity_wipe(&s_unverified, sizeof s_unverified);
        }
        if (kind == XIAOTAI_IDENTITY_APPLY_SAVE || kind == XIAOTAI_IDENTITY_APPLY_ERASE) {
            s_commit_failed = result != XIAOTAI_OK;
            if (!result && kind == XIAOTAI_IDENTITY_APPLY_ERASE && job->pending) {
                clear_pending();
                /* A clean reload may now queue behind a second erase.
                 * That erase no longer owns the recovery scratch. */
                for (size_t i = 0; i < IDENTITY_JOBS; ++i)
                    if (s_jobs[i].kind == XIAOTAI_IDENTITY_APPLY_ERASE) s_jobs[i].pending = false;
            }
            if (!result) xiaotai_identity_wipe(&s_unverified, sizeof s_unverified);
        }
        if (result == XIAOTAI_OK) {
            /* A non-VALID reload must revoke stale credentials even after a
             * failed write. Only activation needs proof of a trusted commit. */
            bool activating = kind == XIAOTAI_IDENTITY_APPLY_RELOAD && state == XIAOTAI_IDENTITY_VALID;
            bool trusted = !activating || (!s_commit_failed && (!s_unverified.device_id[0] ||
                                          first_identity_equal(&s_unverified, loaded)));
            if (job->exclusive && kind == XIAOTAI_IDENTITY_APPLY_ERASE) s_restart_erase = true;
            else if (trusted) {
                (void)xiaotai_identity_apply(kind, kind == XIAOTAI_IDENTITY_APPLY_SAVE ? job->save : loaded, state);
                if (activating)
                    xiaotai_identity_wipe(&s_unverified, sizeof s_unverified);
            }
            identity_count_job(kind == XIAOTAI_IDENTITY_APPLY_SAVE ? IDENTITY_SAVED
                : (kind == XIAOTAI_IDENTITY_APPLY_RELOAD ? IDENTITY_LOADED : IDENTITY_ERASED));
        } else if (kind != XIAOTAI_IDENTITY_APPLY_ERASE) {
            identity_count_job(kind == XIAOTAI_IDENTITY_APPLY_SAVE ? IDENTITY_SAVE_FAILED : IDENTITY_LOAD_FAILED);
        }
        job->finished = true;
    } else result = XIAOTAI_ERR_INVALID_STATE;
    records_unlock();
    if (loaded) xiaotai_identity_wipe(loaded, sizeof(*loaded));
    if (job->save) {
        xiaotai_identity_wipe(job->save, sizeof(*job->save));
        xiaotai_mem_free(job->save);
    }
    if (done) done(result, ctx);
    release(job);
    return result;
}

static void committed(xiaotai_err_t result, void *ctx)
{
    (void)finish(ctx, result, NULL, XIAOTAI_IDENTITY_ABSENT, false);
}

static xiaotai_err_t run_reload(identity_job_t *job)
{
    xiaotai_identity_t loaded = {.device_id = ""};
    xiaotai_identity_state_t state;
    bool recovery = false;
    const xiaotai_err_t err = identity_load_recover(&job->settings, &loaded, &state, &recovery);
    return finish(job, err, &loaded, state, recovery);
}

static void reload_task(void *ctx)
{
    (void)run_reload(ctx);
    xiaotai_task_exit();
}

xiaotai_err_t first_identity_recover(void)
{
    if (!xiaotai_identity_ready() || xiaotai_in_isr()) return XIAOTAI_ERR_INVALID_STATE;
    identity_job_t *job = reserve(XIAOTAI_IDENTITY_APPLY_RELOAD, true, NULL, NULL);
    if (!job) return XIAOTAI_ERR_BUSY;
    if (job->pending) return run_reload(job);
    release(job);
    return XIAOTAI_OK;
}

static xiaotai_err_t handover(xiaotai_identity_apply_t kind, const xiaotai_identity_t *identity,
                             bool exclusive, xiaotai_identity_done_fn_t done, void *ctx)
{
    if (!xiaotai_identity_ready() || xiaotai_in_isr()) return XIAOTAI_ERR_INVALID_STATE;
    /* Bounded arbitration between callers; flash processing never holds it. */
    if (!xiaotai_mutex_lock(&s_handover, 10U)) return XIAOTAI_ERR_TIMEOUT;
    xiaotai_err_t err = XIAOTAI_ERR_NO_MEM;
    identity_job_t *job = reserve(kind, exclusive, done, ctx);
    if (job) {
        const xiaotai_identity_settings_t *settings = &job->settings;
        if (kind == XIAOTAI_IDENTITY_APPLY_RELOAD) {
            const xiaotai_task_config_t task = {
                .name = "identity_reload", .entry = reload_task, .arg = job,
                .stack_bytes = XIAOTAI_IDENTITY_RELOAD_STACK_BYTES,
                .stack = XIAOTAI_MEM_BULK, .priority = 1, .core = XIAOTAI_CORE_ANY,
            };
            xiaotai_task_t handle;
            err = xiaotai_task_create(&task, &handle) == XIAOTAI_OK ? XIAOTAI_OK : XIAOTAI_ERR_NO_MEM;
        } else {
            xiaotai_kv_op_t ops[XIAOTAI_IDENTITY_OPS_MAX];
            uint8_t record[XIAOTAI_IDENTITY_RECORD_BYTES];
            size_t count = 0;
            if (kind == XIAOTAI_IDENTITY_APPLY_SAVE) {
                if (xiaotai_identity_state() == XIAOTAI_IDENTITY_UNREADABLE || job->pending) {
                    err = XIAOTAI_ERR_INVALID_STATE;
                } else {
                    job->save = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof(*job->save));
                    if (job->save) {
                        *job->save = *identity;
                        count = xiaotai_identity_layout_save_ops(settings, job->save, record, ops);
                    }
                }
            } else {
                count = xiaotai_identity_layout_erase_ops(settings, ops);
            }
            if (count) err = xiaotai_kv_commit_async(settings->space, ops, count, committed, job);
            xiaotai_identity_wipe(record, sizeof(record));
        }
        if (err != XIAOTAI_OK) {
            if (job->save) {
                xiaotai_identity_wipe(job->save, sizeof(*job->save));
                xiaotai_mem_free(job->save);
            }
            release(job);
        }
    }
    if (err == XIAOTAI_ERR_NO_MEM) identity_count_job(IDENTITY_REFUSED);
    xiaotai_mutex_unlock(&s_handover);
    return err;
}

xiaotai_err_t xiaotai_identity_save(const xiaotai_identity_t *identity, xiaotai_identity_done_fn_t done, void *ctx)
{
    if (!xiaotai_identity_valid(identity)) return XIAOTAI_ERR_INVALID_ARG;
    return handover(XIAOTAI_IDENTITY_APPLY_SAVE, identity, false, done, ctx);
}

xiaotai_err_t xiaotai_identity_erase(xiaotai_identity_done_fn_t done, void *ctx)
{
    return handover(XIAOTAI_IDENTITY_APPLY_ERASE, NULL, false, done, ctx);
}

xiaotai_err_t xiaotai_identity_erase_for_restart(xiaotai_identity_done_fn_t done, void *ctx)
{
    if (!done) return XIAOTAI_ERR_INVALID_ARG;
    return handover(XIAOTAI_IDENTITY_APPLY_ERASE, NULL, true, done, ctx);
}

void xiaotai_identity_publish_restart_erase(void)
{
    if (!s_created) return;
    records_lock();
    if (s_restart_erase) {
        (void)xiaotai_identity_apply(XIAOTAI_IDENTITY_APPLY_ERASE, NULL, XIAOTAI_IDENTITY_ABSENT);
        s_restart_erase = false;
    }
    records_unlock();
}

xiaotai_err_t xiaotai_identity_reload(xiaotai_identity_done_fn_t done, void *ctx)
{
    return handover(XIAOTAI_IDENTITY_APPLY_RELOAD, NULL, false, done, ctx);
}

/* A first grant must stay invisible to readers until the storage worker has
 * committed it AND the deployed layout has been read back. An exclusive job
 * blocks erase/reload/save admission without holding a mutex across I/O. */
typedef struct {
    xiaotai_signal_t ready;
    xiaotai_err_t result;
} first_commit_t;

static void first_committed(xiaotai_err_t result, void *ctx)
{
    first_commit_t *commit = ctx;
    commit->result = result;
    xiaotai_signal_give(&commit->ready);
}

static xiaotai_err_t commit_wait(const char *space, const xiaotai_kv_op_t *ops, size_t count)
{
    first_commit_t commit;
    xiaotai_err_t err = xiaotai_signal_init(&commit.ready);
    if (err) return err;
    err = xiaotai_kv_commit_async(space, ops, count, first_committed, &commit);
    if (!err) {
        /* A handed-over write cannot be abandoned, even after a disconnect. */
        while (!xiaotai_signal_take(&commit.ready, XIAOTAI_WAIT_FOREVER)) {}
        err = commit.result;
    }
    xiaotai_signal_deinit(&commit.ready);
    return err;
}

static xiaotai_err_t first_write(const xiaotai_identity_settings_t *settings, const xiaotai_identity_t *candidate)
{
    xiaotai_kv_op_t ops[XIAOTAI_IDENTITY_OPS_MAX];
    uint8_t record[XIAOTAI_IDENTITY_RECORD_BYTES];
    size_t count = xiaotai_identity_layout_save_ops(settings, candidate, record, ops);
    xiaotai_err_t err = commit_wait(settings->space, ops, count);
    xiaotai_identity_wipe(record, sizeof record);
    return err;
}

/* Compare both fixed arrays in full. A NUL permanently masks the rest of
 * that field without depending on the contents of unused storage bytes. */
static unsigned field_difference(const char *a, const char *b, size_t size)
{
    unsigned left = ~0U, right = ~0U;
    volatile unsigned diff = 0;
    for (size_t i = 0; i < size; ++i) {
        unsigned x = (unsigned char)a[i], y = (unsigned char)b[i];
        left &= 0U - (x != 0U);
        right &= 0U - (y != 0U);
        diff |= (x & left) ^ (y & right);
    }
    return diff | left | right;
}

static bool first_identity_equal(const xiaotai_identity_t *a, const xiaotai_identity_t *b)
{
    if (!a || !b) return false;
    unsigned id = field_difference(a->device_id, b->device_id, sizeof a->device_id);
    unsigned key = field_difference(a->device_key, b->device_key, sizeof a->device_key);
    return (id | key | (a->device_id[0] == 0) | (a->device_key[0] == 0)) == 0;
}

static bool matches_expected(const xiaotai_identity_t *id)
{
    return first_identity_equal(id, &s_expected) && !strcmp(id->client_id, s_expected.client_id);
}

/* Return before the readback allocates its own WAL buffer on the reload stack. */
static xiaotai_err_t write_stage(const char *space)
{
    uint8_t blob[IDENTITY_WAL_BYTES];
    identity_wal_encode(blob, &s_expected);
    const xiaotai_kv_op_t op = {.kind = XIAOTAI_KV_OP_SET, .key = IDENTITY_WAL_KEY,
                               .data = blob, .size = sizeof blob};
    s_pending = STAGING;
    xiaotai_err_t err = commit_wait(space, &op, 1);
    xiaotai_identity_wipe(blob, sizeof blob);
    return err;
}

static xiaotai_err_t stage(const char *space, xiaotai_identity_t *readback)
{
    xiaotai_err_t err = write_stage(space);
    if (err) return err;
    s_pending = PRIMARY;
    err = identity_wal_read(space, readback);
    if (err == XIAOTAI_ERR_NOT_FOUND || (!err && !matches_expected(readback))) return XIAOTAI_ERR_INVALID_RESPONSE;
    return err;
}

static xiaotai_err_t verify_strings(const char *space, xiaotai_identity_t *id)
{
    xiaotai_identity_wipe(id, sizeof *id);
    /* Require all three entries. Bound each read to the expected terminator:
     * a matching prefix with an extra suffix cannot pass readback. */
    xiaotai_err_t err = xiaotai_kv_get_str(space, XIAOTAI_IDENTITY_KEY_DEVICE_ID, id->device_id,
                                          strlen(s_expected.device_id) + 1U, XIAOTAI_KV_WAIT_MAX_MS);
    if (!err) err = xiaotai_kv_get_str(space, XIAOTAI_IDENTITY_KEY_SECRET, id->device_key,
                                       strlen(s_expected.device_key) + 1U, XIAOTAI_KV_WAIT_MAX_MS);
    if (!err) err = xiaotai_kv_get_str(space, XIAOTAI_IDENTITY_KEY_CLIENT_ID, id->client_id,
                                       strlen(s_expected.client_id) + 1U, XIAOTAI_KV_WAIT_MAX_MS);
    if (err == XIAOTAI_ERR_NOT_FOUND || err == XIAOTAI_ERR_INVALID_ARG || err == XIAOTAI_ERR_INVALID_SIZE ||
        (!err && !matches_expected(id))) return XIAOTAI_ERR_INVALID_RESPONSE;
    return err;
}

static xiaotai_err_t remove_wal(const char *space)
{
    s_pending = REMOVING;
    const xiaotai_kv_op_t erase = {.kind = XIAOTAI_KV_OP_ERASE, .key = IDENTITY_WAL_KEY};
    return commit_wait(space, &erase, 1);
}

static xiaotai_err_t roll_forward(const xiaotai_identity_settings_t *settings, xiaotai_identity_t *id)
{
    xiaotai_err_t err = first_write(settings, &s_expected);
    if (err) return err;
    if (settings->layout == XIAOTAI_IDENTITY_LAYOUT_RECORD) {
        xiaotai_identity_state_t state;
        err = xiaotai_identity_layout_read(settings, id, &state);
        if (!err && (state != XIAOTAI_IDENTITY_VALID || !matches_expected(id))) err = XIAOTAI_ERR_INVALID_RESPONSE;
    } else {
        err = verify_strings(settings->space, id);
        if (err) return err;
        err = remove_wal(settings->space);
    }
    if (!err) clear_pending();
    return err;
}

xiaotai_err_t identity_load_recover(const xiaotai_identity_settings_t *settings, xiaotai_identity_t *id,
                                    xiaotai_identity_state_t *state, bool *recovery)
{
    *state = XIAOTAI_IDENTITY_UNREADABLE;
    *recovery = true;
    if (settings->layout == XIAOTAI_IDENTITY_LAYOUT_RECORD) {
        *recovery = s_pending == RECORD_WRITE;
        const xiaotai_err_t err = xiaotai_identity_layout_read(settings, id, state);
        if (err || !*recovery) return err;
        /* Never resurrect a candidate whose write was refused. Prove the
         * actual single-entry value durable, including a cached overwrite. */
        if (*state != XIAOTAI_IDENTITY_VALID) return XIAOTAI_ERR_INVALID_RESPONSE;
        s_expected = *id;
    } else {
        xiaotai_err_t err = identity_wal_read(settings->space, id);
        if (err == XIAOTAI_ERR_NOT_FOUND) {
            if (s_pending == PRIMARY) return XIAOTAI_ERR_INVALID_RESPONSE;
            if (s_pending != REMOVING) {
                *recovery = false;
                err = xiaotai_identity_layout_read(settings, id, state);
                if (!err && s_pending != CLEAN) clear_pending();
                return err;
            }
            /* Removal may only be cached. Never rewrite a changed primary. */
            err = verify_strings(settings->space, id);
            if (!err) err = remove_wal(settings->space);
            if (!err) {
                clear_pending();
                *state = XIAOTAI_IDENTITY_VALID;
            }
            return err;
        } else if (err) {
            if (s_pending == CLEAN) s_pending = PROBE;
            return err;
        } else {
            if (s_pending != CLEAN && s_pending != PROBE && !matches_expected(id))
                return XIAOTAI_ERR_INVALID_RESPONSE;
            if (s_pending == STAGING) {
                /* Only recommit the candidate actually visible in storage. */
                err = stage(settings->space, id);
                if (err) return err;
            }
            s_expected = *id;
            s_pending = PRIMARY;
        }
    }
    const xiaotai_err_t err = roll_forward(settings, id);
    if (!err) *state = XIAOTAI_IDENTITY_VALID;
    return err;
}

xiaotai_err_t first_identity_replace(uint32_t generation, const char *id, const char *key)
{
    xiaotai_identity_t candidate = {.device_id = ""};
    if (!id || !key || !*id || !*key || strnlen(id, sizeof candidate.device_id) == sizeof candidate.device_id ||
        strnlen(key, sizeof candidate.device_key) == sizeof candidate.device_key) return XIAOTAI_ERR_INVALID_ARG;
    if (!xiaotai_identity_ready() || xiaotai_in_isr()) return XIAOTAI_ERR_INVALID_STATE;
    identity_job_t *job = reserve(XIAOTAI_IDENTITY_APPLY_SAVE, true, NULL, NULL);
    if (!job) return XIAOTAI_ERR_BUSY;
    records_lock();
    const bool blocked = job->silent || job->pending || s_commit_failed;
    records_unlock();
    if (blocked || xiaotai_identity_state() != XIAOTAI_IDENTITY_VALID ||
        generation != xiaotai_identity_generation()) {
        release(job);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    memcpy(candidate.device_id, id, strlen(id));
    memcpy(candidate.device_key, key, strlen(key));
    const xiaotai_identity_settings_t settings = job->settings;
    s_expected = candidate;
    xiaotai_err_t err = XIAOTAI_OK;
    if (settings.layout == XIAOTAI_IDENTITY_LAYOUT_STRINGS) err = stage(settings.space, &candidate);
    else s_pending = RECORD_WRITE;
    if (!err) err = roll_forward(&settings, &candidate);
    records_lock();
    if (job->silent) err = XIAOTAI_ERR_INVALID_STATE;
    if (!err) (void)xiaotai_identity_apply(XIAOTAI_IDENTITY_APPLY_SAVE, &candidate, XIAOTAI_IDENTITY_VALID);
    if (!job->silent) identity_count_job(err ? IDENTITY_SAVE_FAILED : IDENTITY_SAVED);
    records_unlock();
    xiaotai_identity_wipe(&candidate, sizeof candidate);
    release(job);
    return err;
}

static xiaotai_err_t install_verified(const xiaotai_identity_t *candidate)
{
    if (!xiaotai_identity_valid(candidate)) return XIAOTAI_ERR_INVALID_ARG;
    if (!xiaotai_identity_ready() || xiaotai_in_isr()) return XIAOTAI_ERR_INVALID_STATE;
    if (!xiaotai_mutex_lock(&s_handover, 10U)) return XIAOTAI_ERR_BUSY;
    identity_job_t *job = reserve(XIAOTAI_IDENTITY_APPLY_SAVE, true, NULL, NULL);
    xiaotai_mutex_unlock(&s_handover);
    if (!job) return XIAOTAI_ERR_BUSY;

    const xiaotai_identity_settings_t settings = job->settings;
    xiaotai_identity_t stored = {.device_id = ""};
    xiaotai_identity_state_t state = xiaotai_identity_state();
    xiaotai_err_t err = XIAOTAI_OK;
    if (state == XIAOTAI_IDENTITY_UNREADABLE || job->pending) {
        err = XIAOTAI_ERR_INVALID_STATE;
    } else if (state == XIAOTAI_IDENTITY_VALID) {
        err = xiaotai_identity_get(&stored);
        if (!err && !first_identity_equal(&stored, candidate)) err = XIAOTAI_ERR_INVALID_RESPONSE;
    } else {
        records_lock();
        bool must_commit = s_commit_failed;
        bool protected = s_unverified.device_id[0] != 0;
        if (protected && !first_identity_equal(&s_unverified, candidate))
            err = XIAOTAI_ERR_INVALID_RESPONSE;
        records_unlock();

        bool committed_here = false;
        if (!err) err = xiaotai_identity_layout_read(&settings, &stored, &state);
        if (!err && state == XIAOTAI_IDENTITY_VALID) {
            bool matches = first_identity_equal(&stored, candidate);
            if (!must_commit && !matches) err = XIAOTAI_ERR_INVALID_RESPONSE;
            /* A later open failure cannot invalidate an earlier commit.
             * A readable cache alone, without that commit, proves nothing. */
            if (protected && matches) must_commit = false;
        }
        if (!err && state == XIAOTAI_IDENTITY_UNREADABLE) err = XIAOTAI_ERR_INVALID_STATE;
        if (!err && (state != XIAOTAI_IDENTITY_VALID || must_commit)) {
            err = first_write(&settings, candidate);
            committed_here = !err;
            must_commit = !committed_here;
            if (!err) err = xiaotai_identity_layout_read(&settings, &stored, &state);
            if (!err && (state != XIAOTAI_IDENTITY_VALID || !first_identity_equal(&stored, candidate)))
                err = XIAOTAI_FAIL;
        }
        records_lock();
        if (job->silent) {
            err = XIAOTAI_ERR_INVALID_STATE;
        } else {
            s_commit_failed = must_commit;
            if (!err) {
                xiaotai_identity_wipe(&s_unverified, sizeof s_unverified);
                (void)xiaotai_identity_apply(XIAOTAI_IDENTITY_APPLY_SAVE, &stored, state);
            } else if (committed_here) {
                s_unverified = *candidate;
            }
            identity_count_job(err ? IDENTITY_SAVE_FAILED : IDENTITY_SAVED);
        }
        records_unlock();
    }
    xiaotai_identity_wipe(&stored, sizeof stored);
    release(job);
    return err;
}

xiaotai_err_t first_identity_read(char *id, size_t id_cap, char *key, size_t key_cap)
{
    if (!id || !key) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_identity_wipe(id, id_cap);
    xiaotai_identity_wipe(key, key_cap);
    if (!xiaotai_identity_ready() || xiaotai_identity_state() == XIAOTAI_IDENTITY_UNREADABLE)
        return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_identity_t stored = {.device_id = ""};
    xiaotai_err_t err = xiaotai_identity_get(&stored);
    if (!err && (id_cap < sizeof stored.device_id || key_cap < sizeof stored.device_key))
        err = XIAOTAI_ERR_INVALID_SIZE;
    if (!err) {
        memcpy(id, stored.device_id, sizeof stored.device_id);
        memcpy(key, stored.device_key, sizeof stored.device_key);
    }
    xiaotai_identity_wipe(&stored, sizeof stored);
    return err;
}

static xiaotai_err_t with_candidate(const char *id, const char *key, bool install)
{
    if (!id || !key || !*id || !*key) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_identity_t input = {.device_id = ""};
    size_t n = strnlen(id, sizeof input.device_id);
    size_t k = strnlen(key, sizeof input.device_key);
    if (n == sizeof input.device_id || k == sizeof input.device_key) return XIAOTAI_ERR_INVALID_SIZE;
    memcpy(input.device_id, id, n);
    memcpy(input.device_key, key, k);
    xiaotai_err_t err;
    if (install) {
        err = install_verified(&input);
    } else {
        xiaotai_identity_t stored = {.device_id = ""};
        err = xiaotai_identity_get(&stored);
        if (!err && !first_identity_equal(&stored, &input)) err = XIAOTAI_ERR_INVALID_RESPONSE;
        xiaotai_identity_wipe(&stored, sizeof stored);
    }
    xiaotai_identity_wipe(&input, sizeof input);
    return err;
}

xiaotai_err_t first_identity_install(const char *id, const char *key) { return with_candidate(id, key, true); }
xiaotai_err_t first_identity_check(const char *id, const char *key) { return with_candidate(id, key, false); }

xiaotai_err_t first_identity_hold(const char *id, const char *key)
{
    if (!xiaotai_identity_ready() || xiaotai_in_isr()) return XIAOTAI_ERR_INVALID_STATE;
    /* Exclusive admission, not a lock across I/O. No save, erase or reload
     * can start between checking the durable pair and finishing delivery. */
    identity_job_t *job = reserve(XIAOTAI_IDENTITY_APPLY_RELOAD, true, NULL, NULL);
    if (!job) {
        records_lock();
        bool erased = s_restart_erase;
        records_unlock();
        return erased ? XIAOTAI_ERR_INVALID_STATE : XIAOTAI_ERR_BUSY;
    }
    records_lock();
    bool trusted = !s_commit_failed && !job->pending && !job->silent;
    records_unlock();
    xiaotai_err_t err = trusted ? first_identity_check(id, key) : XIAOTAI_ERR_INVALID_STATE;
    if (!err) {
        xiaotai_identity_t durable = {.device_id = ""}, active = {.device_id = ""};
        xiaotai_identity_state_t state;
        err = xiaotai_identity_get(&active);
        if (!err) err = xiaotai_identity_layout_read(&job->settings, &durable, &state);
        if (!err && state != XIAOTAI_IDENTITY_VALID) err = XIAOTAI_ERR_INVALID_STATE;
        if (!err && !first_identity_equal(&active, &durable)) err = XIAOTAI_ERR_INVALID_RESPONSE;
        xiaotai_identity_wipe(&active, sizeof active);
        xiaotai_identity_wipe(&durable, sizeof durable);
    }
    records_lock();
    if (job->silent) err = XIAOTAI_ERR_INVALID_STATE;
    if (!err) s_delivery = job;
    records_unlock();
    if (err) release(job);
    return err;
}

void first_identity_release(void)
{
    records_lock();
    identity_job_t *job = s_delivery;
    s_delivery = NULL;
    records_unlock();
    if (job) release(job);
}
