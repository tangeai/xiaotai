// SPDX-License-Identifier: MIT
/* BR28 task-only app output. The producer never takes the SDK console mutex. */
#ifdef XIAOTAI_BYLE_LOG_SDK_HEADER
#include XIAOTAI_BYLE_LOG_SDK_HEADER
#else
#include "os/os_api.h"
#include "system/spinlock.h"
#include "system/generic/log.h"
#endif

#include "xiaotai/port/log.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

enum { SLOTS = 4, BYTES = 256 };
typedef struct {
    char line[BYTES];
    bool ready;
} slot_t;

static DEFINE_SPINLOCK(s_lock);
static slot_t s_slots[SLOTS];
static unsigned s_head, s_count;
static uint32_t s_dropped;
static xiaotai_task_t s_worker;
static bool s_starting, s_running;
/* The SDK compiles out log_* sites below __LOG_LEVEL (0xff in release). */
enum {
    SYSTEM_MAX = __LOG_LEVEL > __LOG_ERROR ? XIAOTAI_LOG_LEVEL_OFF :
                 __LOG_LEVEL > __LOG_WARN ? XIAOTAI_LOG_LEVEL_ERROR :
                 __LOG_LEVEL > __LOG_INFO ? XIAOTAI_LOG_LEVEL_WARN :
                 __LOG_LEVEL > __LOG_DEBUG ? XIAOTAI_LOG_LEVEL_INFO : XIAOTAI_LOG_LEVEL_DEBUG
};
static uint8_t s_system = SYSTEM_MAX < XIAOTAI_LOG_LEVEL_WARN ? SYSTEM_MAX : XIAOTAI_LOG_LEVEL_WARN;

static bool task_context(void)
{
    /* OSRunning is a startup mask. Never enter log_gate's lockset helpers
     * from an ISR or while holding the SDK IRQ or global CPU lock. */
    return !OSRunning && !is_cpu_int_nesting() && !irq_lock_cnt[OS_CPU_ID] &&
           !cpu_lock_cnt[OS_CPU_ID] && !cpu_irq_disabled();
}

bool byle_log_ready(void)
{
    if (!task_context()) return false;
    spin_lock(&s_lock);
    bool ready = s_running;
    spin_unlock(&s_lock);
    return ready;
}

uint32_t byle_log_dropped(void)
{
    spin_lock(&s_lock);
    uint32_t dropped = s_dropped;
    spin_unlock(&s_lock);
    return dropped;
}

static void count_drop(void)
{
    if (s_dropped != UINT32_MAX) ++s_dropped;
}

void byle_log_write(const char *format, ...)
{
    if (!task_context()) return;
    spin_lock(&s_lock);
    if (!s_running || s_count == SLOTS) {
        count_drop();
        spin_unlock(&s_lock);
        return;
    }
    slot_t *slot = &s_slots[(s_head + s_count) % SLOTS];
    ++s_count;
    spin_unlock(&s_lock);

    /* Keep the slot private until the entire line is ready. Leave room for
     * LF and NUL even when the SDK returns the untruncated length. */
    char *line = slot->line;
    va_list args;
    va_start(args, format);
    int n = vsnprintf(line, BYTES - 1, format, args);
    va_end(args);
    size_t len = n < 0 ? 0 : (size_t)n;
    if (len > BYTES - 2) {
        len = BYTES - 2 - 3;
        while (len && ((unsigned char)line[len] & 0xc0) == 0x80) --len;
        memcpy(line + len, "...", 3);
        len += 3;
    }
    for (size_t i = 0; i < len; ++i) {
        if (!line[i] || line[i] == '\r' || line[i] == '\n') line[i] = ' ';
    }
    if (n >= 0) line[len++] = '\n';
    line[len] = '\0';

    spin_lock(&s_lock);
    if (n < 0) count_drop();
    slot->ready = true;
    spin_unlock(&s_lock);
    xiaotai_task_notify(&s_worker);
}

static void output_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (!xiaotai_task_wait_notify(XIAOTAI_WAIT_FOREVER)) xiaotai_delay_ms(10);
        /* Notifications coalesce. A slower producer at the head will wake
         * us again after publishing. Keep the slot reserved across puts. */
        for (;;) {
            spin_lock(&s_lock);
            slot_t *slot = &s_slots[s_head];
            bool ready = s_count && slot->ready;
            spin_unlock(&s_lock);
            if (!ready) break;

            /* Pinned SDK puts emits the supplied bytes without adding LF. */
            if (slot->line[0]) (void)puts(slot->line);
            spin_lock(&s_lock);
            slot->ready = false;
            s_head = (s_head + 1) % SLOTS;
            --s_count;
            spin_unlock(&s_lock);
        }
    }
}

/* Under s_lock. The pinned log_level is a single signed-byte store.
 * log_print accepts SDK levels >= this value. 0xff would become -1. */
static void apply_system(uint8_t level)
{
    static const uint8_t sdk[] = {__LOG_CHAR, __LOG_ERROR, __LOG_WARN, __LOG_INFO, __LOG_DEBUG};
    log_level(sdk[level]);
    s_system = level;
}

uint8_t xiaotai_log_system_level_max(void) { return SYSTEM_MAX; }

uint8_t xiaotai_log_system_level(void)
{
    spin_lock(&s_lock);
    uint8_t level = s_system;
    spin_unlock(&s_lock);
    return level;
}

xiaotai_err_t xiaotai_log_set_system_level(uint8_t level)
{
    if (level > xiaotai_log_system_level_max()) return XIAOTAI_ERR_INVALID_ARG;
    spin_lock(&s_lock);
    apply_system(level);
    spin_unlock(&s_lock);
    return XIAOTAI_OK;
}

void xiaotai_log_start(void)
{
    if (!task_context()) return;
    spin_lock(&s_lock);
    apply_system(s_system);
    bool start = !s_running && !s_starting;
    if (start) s_starting = true;
    spin_unlock(&s_lock);
    if (!start) return;

    const xiaotai_task_config_t config = {
        .name = "xt_log", .entry = output_task, .stack_bytes = 2048,
        .stack = XIAOTAI_MEM_INTERNAL, .priority = 2, .core = XIAOTAI_CORE_ANY,
    };
    xiaotai_err_t result = xiaotai_task_create(&config, &s_worker);
    spin_lock(&s_lock);
    s_running = result == XIAOTAI_OK;
    s_starting = false;
    spin_unlock(&s_lock);
}

void xiaotai_log_quiet_for_restart(void)
{
    const uint8_t level = xiaotai_log_level();
    if (level == XIAOTAI_LOG_LEVEL_WARN || level == XIAOTAI_LOG_LEVEL_INFO)
        (void)xiaotai_log_set_level(XIAOTAI_LOG_LEVEL_ERROR);
    spin_lock(&s_lock);
    if (s_system <= XIAOTAI_LOG_LEVEL_WARN) apply_system(XIAOTAI_LOG_LEVEL_OFF);
    spin_unlock(&s_lock);
}
