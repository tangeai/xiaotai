// SPDX-License-Identifier: MIT
/* The app threshold of xiaotai/port/log.h and the per-module thresholds: the
 * same on every platform. All static: a line costs one atomic load, or one
 * short table walk while a module threshold is set, and never allocates. */
#include "xiaotai/port/atomic.h"
#include <string.h>

#include "xiaotai/port/log.h"

enum {
    LOG_SEQLOCK_RETRIES = 4U,
    LOG_NAME_GENERATIONS = 4U,
};

typedef struct {
    /* Even: stable snapshot; odd: writer rewriting this slot's name/level. */
    atomic_uint seq;
    /* Stored as atomic bytes so lock-free readers never race with a rewrite
     * (C11 UB). name[XIAOTAI_LOG_MODULE_NAME_MAX] stays zero. */
    atomic_uchar name[XIAOTAI_LOG_MODULE_NAME_MAX + 1U];
    atomic_uchar level;                  /* XIAOTAI_LOG_LEVEL_INHERIT: the slot is free */
    atomic_uchar text_idx;               /* active generation index into text[] */
    /* Writer-maintained NUL-terminated generations for xiaotai_log_module_at(). */
    uint8_t text_used;
    uint8_t text_next;
    char text[LOG_NAME_GENERATIONS][XIAOTAI_LOG_MODULE_NAME_MAX + 1U];
} log_module_t;

static atomic_uint s_level = XIAOTAI_LOG_LEVEL_INFO;
static log_module_t s_modules[XIAOTAI_LOG_MODULES_MAX];
/* Slots used at least once. Zero until the first module threshold, which is
 * what keeps the common path to one load. */
static atomic_uint s_used;

static bool slot_name_equals(const log_module_t *slot, const char *tag)
{
    for (size_t k = 0; k <= XIAOTAI_LOG_MODULE_NAME_MAX; ++k) {
        const unsigned char c = atomic_load_explicit(&slot->name[k], memory_order_acquire);
        if (c != (unsigned char)tag[k]) return false;
        if (c == '\0') return true;
    }
    return false;
}

bool xiaotai_log_enabled(uint8_t level, const char *tag)
{
    const unsigned used = atomic_load_explicit(&s_used, memory_order_acquire);
    if (tag && tag[0]) {
        for (unsigned i = 0; i < used; ++i) {
            const log_module_t *slot = &s_modules[i];
            for (unsigned attempt = 0; attempt < LOG_SEQLOCK_RETRIES; ++attempt) {
                const unsigned seq1 = atomic_load_explicit(&slot->seq, memory_order_acquire);
                if (seq1 & 1U) continue;
                const uint8_t own = atomic_load_explicit(&slot->level, memory_order_acquire);
                if (own == XIAOTAI_LOG_LEVEL_INHERIT) {
                    if (atomic_load_explicit(&slot->seq, memory_order_acquire) == seq1) break;
                    continue;
                }
                const bool matched = slot_name_equals(slot, tag);
                if (atomic_load_explicit(&slot->seq, memory_order_acquire) != seq1) continue;
                if (matched) return level <= own;
                break;
            }
        }
    }
    return level <= atomic_load_explicit(&s_level, memory_order_relaxed);
}

xiaotai_err_t xiaotai_log_set_level(uint8_t level)
{
    if (level > XIAOTAI_LOG_LEVEL_DEBUG) return XIAOTAI_ERR_INVALID_ARG;
    atomic_store(&s_level, level);
    return XIAOTAI_OK;
}

uint8_t xiaotai_log_level(void) { return (uint8_t)atomic_load(&s_level); }
uint8_t xiaotai_log_level_max(void) { return (uint8_t)XIAOTAI_LOG_LEVEL_CEILING; }

static bool name_valid(const char *tag)
{
    size_t length = 0;
    for (; tag && tag[length]; ++length) {
        const char c = tag[length];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.';
        if (!ok || length >= XIAOTAI_LOG_MODULE_NAME_MAX) return false;
    }
    return length > 0;
}

/* Writers are the console task only, so they need no lock among themselves;
 * readers are every task that logs. A free slot's name and level are published
 * under its per-slot seqlock with atomic byte writes, so concurrent readers
 * never observe torn matches or data races. */
xiaotai_err_t xiaotai_log_set_module_level(const char *tag, uint8_t level)
{
    if (!name_valid(tag) || (level > XIAOTAI_LOG_LEVEL_DEBUG && level != XIAOTAI_LOG_LEVEL_INHERIT)) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    const unsigned used = atomic_load_explicit(&s_used, memory_order_acquire);
    log_module_t *slot = NULL;
    for (unsigned i = 0; i < used; ++i) {
        const bool taken =
            atomic_load_explicit(&s_modules[i].level, memory_order_acquire) != XIAOTAI_LOG_LEVEL_INHERIT;
        if (taken && slot_name_equals(&s_modules[i], tag)) {
            atomic_store_explicit(&s_modules[i].level, level, memory_order_release);
            return XIAOTAI_OK;
        }
        if (!taken && !slot) slot = &s_modules[i];
    }
    if (level == XIAOTAI_LOG_LEVEL_INHERIT) return XIAOTAI_OK;
    const bool fresh = !slot;
    if (fresh) {
        if (used >= XIAOTAI_LOG_MODULES_MAX) return XIAOTAI_ERR_NO_MEM;
        slot = &s_modules[used];
    }
    uint8_t chosen = 0U;
    bool need_copy = true;
    for (uint8_t g = 0; g < slot->text_used; ++g) {
        if (strcmp(slot->text[g], tag) == 0) {
            chosen = g;
            need_copy = false;
            break;
        }
    }
    if (need_copy) {
        chosen = slot->text_next;
        slot->text_next = (uint8_t)((slot->text_next + 1U) & (LOG_NAME_GENERATIONS - 1U));
        if (slot->text_used < LOG_NAME_GENERATIONS) ++slot->text_used;
    }
    const unsigned seq = atomic_load_explicit(&slot->seq, memory_order_relaxed);
    atomic_store_explicit(&slot->seq, seq + 1U, memory_order_release);
    const size_t len = strlen(tag);
    for (size_t k = 0; k <= XIAOTAI_LOG_MODULE_NAME_MAX; ++k) {
        const unsigned char c = k < len ? (unsigned char)tag[k] : 0U;
        atomic_store_explicit(&slot->name[k], c, memory_order_release);
        if (need_copy) slot->text[chosen][k] = (char)c;
    }
    atomic_store_explicit(&slot->text_idx, chosen, memory_order_release);
    atomic_store_explicit(&slot->level, level, memory_order_release);
    atomic_store_explicit(&slot->seq, seq + 2U, memory_order_release);
    if (fresh) atomic_store_explicit(&s_used, used + 1U, memory_order_release);
    return XIAOTAI_OK;
}

bool xiaotai_log_module_at(size_t index, const char **tag, uint8_t *level)
{
    const unsigned used = atomic_load_explicit(&s_used, memory_order_acquire);
    for (unsigned i = 0; i < used; ++i) {
        const log_module_t *slot = &s_modules[i];
        uint8_t own = XIAOTAI_LOG_LEVEL_INHERIT;
        const char *name = NULL;
        for (unsigned attempt = 0; attempt < LOG_SEQLOCK_RETRIES; ++attempt) {
            const unsigned seq1 = atomic_load_explicit(&slot->seq, memory_order_acquire);
            if (seq1 & 1U) continue;
            const uint8_t cur = atomic_load_explicit(&slot->level, memory_order_acquire);
            if (cur == XIAOTAI_LOG_LEVEL_INHERIT) {
                if (atomic_load_explicit(&slot->seq, memory_order_acquire) == seq1) break;
                continue;
            }
            const uint8_t idx = atomic_load_explicit(&slot->text_idx, memory_order_acquire);
            if (atomic_load_explicit(&slot->seq, memory_order_acquire) != seq1) continue;
            own = cur;
            name = slot->text[idx & (LOG_NAME_GENERATIONS - 1U)];
            break;
        }
        if (own == XIAOTAI_LOG_LEVEL_INHERIT) continue;
        if (index--) continue;
        if (tag) *tag = name;
        if (level) *level = own;
        return true;
    }
    return false;
}
