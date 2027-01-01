// SPDX-License-Identifier: MIT
/* Command (AT) and diagnostics registries. A command line from the console task
 * is split into words and run on the owner task; one command runs at a time. A
 * caller that times out leaves the job to finish; the next caller waits for it.
 * The registries and the job live in one BULK block, allocated with the first
 * registration (the framework's own diagnostic section) and kept. */
#include "xiaotai/port/atomic.h"
#include <string.h>
#include "internal.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/log.h"

typedef struct {
    const char *name;
    const char *help;
    xiaotai_command_fn_t handler;
    xiaotai_command_scope_t scope;
} command_t;

typedef struct {
    const char *name;
    xiaotai_diag_fn_t report;
} diagnostic_t;

typedef struct {
    char line[XIAOTAI_COMMAND_LINE_MAX];
    const char *argv[XIAOTAI_COMMAND_ARGS_MAX];
    int argc;
    const command_t *command;
    xiaotai_reply_t reply;
    xiaotai_err_t result;
    unsigned posted;
    atomic_uint entered, returned;
} job_t;

typedef struct {
    command_t commands[XIAOTAI_FRAMEWORK_MAX_COMMANDS];
    diagnostic_t diagnostics[XIAOTAI_FRAMEWORK_MAX_DIAGNOSTICS];
    size_t diagnostic_count;
    job_t job;
} registry_t;

static _Atomic(registry_t *) s_registry;
static _Atomic size_t s_command_count;
static xiaotai_signal_t s_job_done;
static xiaotai_mutex_t s_job_lock;   /* one caller at a time */
static bool s_job_running;          /* caller lock: true until one caller consumes completion */
static bool s_job_ready;
static uint32_t s_registration_generation = 1;

void fw_commands_reset(void)
{
    if (s_job_ready) {
        xiaotai_signal_deinit(&s_job_done);
        xiaotai_mutex_deinit(&s_job_lock);
    }
    s_job_ready = false;
    atomic_store_explicit(&s_command_count, 0U, memory_order_release);
    registry_t *registry = atomic_load_explicit(&s_registry, memory_order_relaxed);
    atomic_store_explicit(&s_registry, NULL, memory_order_release);
    xiaotai_mem_free(registry);
    s_job_running = false;
    if (++s_registration_generation == 0) ++s_registration_generation;
}

static xiaotai_err_t prepare(void)
{
    if (s_job_ready) return XIAOTAI_OK;
    registry_t *registry = atomic_load_explicit(&s_registry, memory_order_relaxed);
    const bool allocated = !registry;
    if (!registry) {
        registry = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof(*registry));
        if (!registry) return XIAOTAI_ERR_NO_MEM;
    }
    if (xiaotai_signal_init(&s_job_done) != XIAOTAI_OK) {
        if (allocated) xiaotai_mem_free(registry);
        return XIAOTAI_FAIL;
    }
    if (xiaotai_mutex_init(&s_job_lock) != XIAOTAI_OK) {
        xiaotai_signal_deinit(&s_job_done);
        if (allocated) xiaotai_mem_free(registry);
        return XIAOTAI_FAIL;
    }
    if (allocated) {
        atomic_store_explicit(&s_command_count, 0U, memory_order_relaxed);
        atomic_store_explicit(&s_registry, registry, memory_order_release);
    }
    s_job_ready = true;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_command_register(const char *name, const char *help, xiaotai_command_fn_t handler)
{
    if (!name || !handler) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_command_scope_t scope;
    xiaotai_err_t err = xiaotai_command_scope_capture(&scope);
    if (err == XIAOTAI_OK) err = prepare();
    if (err != XIAOTAI_OK) return err;
    registry_t *registry = atomic_load_explicit(&s_registry, memory_order_relaxed);
    const size_t count = atomic_load_explicit(&s_command_count, memory_order_relaxed);
    for (size_t i = 0; i < count; ++i) {
        if (strcmp(registry->commands[i].name, name) == 0) return XIAOTAI_ERR_INVALID_STATE;
    }
    if (count >= XIAOTAI_FRAMEWORK_MAX_COMMANDS) return XIAOTAI_ERR_NO_MEM;
    registry->commands[count] =
        (command_t){.name = name, .help = help ? help : "", .handler = handler, .scope = scope};
    atomic_store_explicit(&s_command_count, count + 1U, memory_order_release);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_command_scope_capture(xiaotai_command_scope_t *scope)
{
    if (!scope) return XIAOTAI_ERR_INVALID_ARG;
    if (!fw_initializing() || !xiaotai_on_owner()) return XIAOTAI_ERR_INVALID_STATE;
    *scope = (xiaotai_command_scope_t){.application = fw_app_current(), .generation = s_registration_generation};
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_command_invoke(xiaotai_command_scope_t scope, xiaotai_command_fn_t handler,
                                    int argc, const char *const *argv, const xiaotai_reply_t *reply)
{
    if (!handler) return XIAOTAI_ERR_INVALID_ARG;
    if (!xiaotai_on_owner() || scope.generation != s_registration_generation) return XIAOTAI_ERR_INVALID_STATE;
    const int16_t previous = fw_app_enter(scope.application);
    const xiaotai_err_t result = handler(argc, argv, reply);
    fw_app_leave(previous);
    return result;
}

size_t xiaotai_command_count(void)
{
    return atomic_load_explicit(&s_command_count, memory_order_acquire);
}

void xiaotai_command_at(size_t index, const char **name, const char **help)
{
    const size_t count = atomic_load_explicit(&s_command_count, memory_order_acquire);
    if (index >= count) return;
    const registry_t *registry = atomic_load_explicit(&s_registry, memory_order_acquire);
    if (!registry) return;
    if (name) *name = registry->commands[index].name;
    if (help) *help = registry->commands[index].help;
}

/* Milliseconds modulo 2^32. Reserve zero for stages not reached yet. */
static unsigned stamp(void)
{
    const unsigned ms = (unsigned)(xiaotai_time_us() / 1000);
    return ms ? ms : 1U;
}

static void report_wait(const job_t *job, const char *reason)
{
    /* Read in reverse publication order. Never inspect the handler's reply
     * or log caller-provided arguments while the job is still running. */
    const unsigned returned = atomic_load(&job->returned);
    const unsigned entered = atomic_load(&job->entered);
    const char *stage = returned ? "completion" : entered ? "handler" : "queued";
    XIAOTAI_LOGW("framework", "command %s name=%s stage=%s posted=%u entered=%u returned=%u now=%u ms",
                 reason, job->command->name, stage, job->posted, entered, returned, stamp());
}

static void run_job(void *ctx)
{
    job_t *job = ctx;
    atomic_store(&job->entered, stamp());
    job->result = xiaotai_command_invoke(job->command->scope, job->command->handler,
                                         job->argc, job->argv, &job->reply);
    atomic_store(&job->returned, stamp());
    xiaotai_signal_give(&s_job_done);
}

static bool is_blank(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

/* Splits at spaces and tabs (a line end counts as one); nothing else separates
 * words and quotes are not interpreted, so a comma or a URL stays inside its
 * word. Returns the word count, or -1 for more than XIAOTAI_COMMAND_ARGS_MAX
 * words: a line that does not fit must not run as a shorter command. */
static int split(char *line, const char **argv)
{
    int argc = 0;
    for (char *cursor = line; *cursor;) {
        while (is_blank(*cursor)) *cursor++ = '\0';
        if (!*cursor) break;
        if (argc >= (int)XIAOTAI_COMMAND_ARGS_MAX) return -1;
        argv[argc++] = cursor;
        while (*cursor && !is_blank(*cursor)) ++cursor;
    }
    return argc;
}

xiaotai_err_t xiaotai_command_run(const char *line, const xiaotai_reply_t *reply, uint32_t timeout_ms)
{
    if (!line || !reply || !reply->write) return XIAOTAI_ERR_INVALID_ARG;
    if (!fw_started() || !s_job_ready || xiaotai_on_owner()) return XIAOTAI_ERR_INVALID_STATE;
    registry_t *registry = atomic_load_explicit(&s_registry, memory_order_acquire);
    if (!registry) return XIAOTAI_ERR_INVALID_STATE;
    if (strlen(line) >= XIAOTAI_COMMAND_LINE_MAX) return XIAOTAI_ERR_INVALID_SIZE;
    if (!xiaotai_mutex_lock(&s_job_lock, timeout_ms)) {
        XIAOTAI_LOGW("framework", "command TIMEOUT stage=admission posted=0 entered=0 returned=0 now=%u ms", stamp());
        return XIAOTAI_ERR_TIMEOUT;
    }
    job_t *job = &registry->job;
    xiaotai_err_t result = XIAOTAI_OK;
    /* A timed-out caller leaves the slot occupied until completion is
     * consumed. Otherwise a delayed old signal may certify a new request. */
    if (s_job_running) {
        if (!xiaotai_signal_take(&s_job_done, timeout_ms)) {
            report_wait(job, "BUSY");
            result = XIAOTAI_ERR_BUSY;
        } else s_job_running = false;
    }
    if (result == XIAOTAI_OK) {
        memset(job, 0, sizeof(*job));
        strcpy(job->line, line);
        job->argc = split(job->line, job->argv);
        if (job->argc <= 0) result = XIAOTAI_ERR_INVALID_ARG;
        const size_t count = atomic_load_explicit(&s_command_count, memory_order_acquire);
        for (size_t i = 0; result == XIAOTAI_OK && i < count && !job->command; ++i) {
            if (strcmp(registry->commands[i].name, job->argv[0]) == 0) job->command = &registry->commands[i];
        }
        if (result == XIAOTAI_OK && !job->command) result = XIAOTAI_ERR_NOT_FOUND;
    }
    if (result == XIAOTAI_OK) {
        job->reply = *reply;
        atomic_init(&job->entered, 0);
        atomic_init(&job->returned, 0);
        job->posted = stamp();
        result = xiaotai_run(run_job, job);
        if (result == XIAOTAI_OK) {
            s_job_running = true;
            if (xiaotai_signal_take(&s_job_done, timeout_ms)) {
                s_job_running = false;
                result = job->result;
            } else {
                report_wait(job, "TIMEOUT");
                result = XIAOTAI_ERR_TIMEOUT;
            }
        }
    }
    xiaotai_mutex_unlock(&s_job_lock);
    return result;
}

xiaotai_err_t fw_diag_add(const char *name, xiaotai_diag_fn_t report)
{
    if (!name || !report) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t err = prepare();
    if (err != XIAOTAI_OK) return err;
    registry_t *registry = atomic_load_explicit(&s_registry, memory_order_relaxed);
    if (registry->diagnostic_count >= XIAOTAI_FRAMEWORK_MAX_DIAGNOSTICS) return XIAOTAI_ERR_NO_MEM;
    registry->diagnostics[registry->diagnostic_count++] = (diagnostic_t){.name = name, .report = report};
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_diag_register(const char *name, xiaotai_diag_fn_t report)
{
    if (!name || !report) return XIAOTAI_ERR_INVALID_ARG;
    if (!fw_initializing()) return XIAOTAI_ERR_INVALID_STATE;
    return fw_diag_add(name, report);
}

void xiaotai_diag_report(const char *name, const xiaotai_reply_t *out)
{
    const registry_t *registry = atomic_load_explicit(&s_registry, memory_order_acquire);
    if (!out || !out->write || !registry) return;
    for (size_t i = 0; i < registry->diagnostic_count; ++i) {
        if (!name || strcmp(registry->diagnostics[i].name, name) == 0) registry->diagnostics[i].report(out);
    }
}

void xiaotai_diag_visit_sections(const char *name, xiaotai_diag_visit_fn_t visit, void *ctx)
{
    const registry_t *registry = atomic_load_explicit(&s_registry, memory_order_acquire);
    if (!visit || !registry) return;
    for (size_t i = 0; i < registry->diagnostic_count; ++i) {
        const diagnostic_t *section = &registry->diagnostics[i];
        if (!name || strcmp(name, section->name) == 0) visit(section->name, section->report, ctx);
    }
}
