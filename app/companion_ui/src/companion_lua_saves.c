// SPDX-License-Identifier: MIT
/* PSRAM-safe RAM cache + asynchronous [owner] KV persistence for Lua UI saves.
 * Zero Flash/NVS access on the [ui] PSRAM stack: [ui] reads/writes only the
 * leaf-locked RAM table and schedules flush on [owner] via xiaotai_run(). */
#include "companion_lua_internal.h"
#include "companion_ui_internal.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xiaotai/framework.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/os.h"

#define LUA_SAVE_SLOT0_NAME "companion.lua.s0"
#define LUA_SAVE_SLOT0_KEY "lua_s0"
#define LUA_SAVE_SLOT1_NAME "companion.lua.s1"
#define LUA_SAVE_SLOT1_KEY "lua_s1"
#define LUA_SAVE_ENTRIES_MAX 16U
#define LUA_SAVE_KEY_MAX 16U

typedef struct {
    char key[LUA_SAVE_KEY_MAX];
    int32_t value;
    bool used;
} lua_save_entry_t;

static xiaotai_mutex_t s_save_lock;
static atomic_bool s_save_lock_ready;
static lua_save_entry_t s_saves[LUA_SAVE_ENTRIES_MAX];
static atomic_bool s_save_dirty;
static atomic_bool s_save_flush_queued;

bool companion_lua_saves_init_primitives(void)
{
    if (!atomic_load(&s_save_lock_ready)) {
        if (xiaotai_mutex_init(&s_save_lock) == XIAOTAI_OK) atomic_store(&s_save_lock_ready, true);
    }
    return atomic_load(&s_save_lock_ready);
}

static bool lock_saves(void)
{
    if (!atomic_load(&s_save_lock_ready)) return false;
    return xiaotai_mutex_lock(&s_save_lock, XIAOTAI_WAIT_FOREVER);
}

static void unlock_saves(void) { xiaotai_mutex_unlock(&s_save_lock); }

bool companion_lua_saves_valid_key(const char *key)
{
    if (!key || !key[0]) return false;
    size_t n = 0U;
    for (; key[n] != '\0'; ++n) {
        if (n + 1U >= LUA_SAVE_KEY_MAX) return false;
        const unsigned char c = (unsigned char)key[n];
        const bool ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
                        (c >= 'a' && c <= 'z') || c == '_' || c == '-' || c == '.';
        if (!ok) return false;
    }
    return n > 0U;
}

static bool pack_saves_locked(char s0[COMPANION_LUA_SAVE_SLOT_MAX + 1U],
                              char s1[COMPANION_LUA_SAVE_SLOT_MAX + 1U])
{
    size_t u0 = 0U, u1 = 0U;
    s0[0] = '\0';
    s1[0] = '\0';
    for (size_t i = 0U; i < LUA_SAVE_ENTRIES_MAX; ++i) {
        if (!s_saves[i].used) continue;
        char entry[40];
        const int n = snprintf(entry, sizeof entry, "%s=%" PRId32 ";", s_saves[i].key, s_saves[i].value);
        if (n <= 0 || (size_t)n >= sizeof entry) return false;
        const size_t len = (size_t)n;
        if (u0 + len <= COMPANION_LUA_SAVE_SLOT_MAX) {
            memcpy(s0 + u0, entry, len + 1U);
            u0 += len;
        } else if (u1 + len <= COMPANION_LUA_SAVE_SLOT_MAX) {
            memcpy(s1 + u1, entry, len + 1U);
            u1 += len;
        } else {
            return false;
        }
    }
    return true;
}

static void parse_saves_locked(const char *text)
{
    if (!text || !text[0]) return;
    const char *p = text;
    while (*p) {
        const char *semi = strchr(p, ';');
        const char *end = semi ? semi : (p + strlen(p));
        const char *eq = memchr(p, '=', (size_t)(end - p));
        if (eq && eq > p && end > eq + 1) {
            const size_t klen = (size_t)(eq - p);
            const size_t vlen = (size_t)(end - (eq + 1));
            if (klen < LUA_SAVE_KEY_MAX && vlen < 16U) {
                char key[LUA_SAVE_KEY_MAX];
                char vbuf[16];
                memcpy(key, p, klen);
                key[klen] = '\0';
                memcpy(vbuf, eq + 1, vlen);
                vbuf[vlen] = '\0';
                const bool lead_ok = (vbuf[0] == '-' && vlen > 1U) ||
                                     (vbuf[0] >= '0' && vbuf[0] <= '9');
                if (companion_lua_saves_valid_key(key) && lead_ok) {
                    errno = 0;
                    char *ep = NULL;
                    const long long v = strtoll(vbuf, &ep, 10);
                    if (errno == 0 && ep && *ep == '\0' && v >= INT32_MIN && v <= INT32_MAX) {
                        int free_idx = -1;
                        bool placed = false;
                        for (size_t i = 0U; i < LUA_SAVE_ENTRIES_MAX; ++i) {
                            if (s_saves[i].used && strcmp(s_saves[i].key, key) == 0) {
                                s_saves[i].value = (int32_t)v;
                                placed = true;
                                break;
                            }
                            if (!s_saves[i].used && free_idx < 0) free_idx = (int)i;
                        }
                        if (!placed && free_idx >= 0) {
                            s_saves[free_idx].used = true;
                            memcpy(s_saves[free_idx].key, key, klen + 1U);
                            s_saves[free_idx].value = (int32_t)v;
                        }
                    }
                }
            }
        }
        p = semi ? (semi + 1) : end;
    }
}

static void saves_flush_owner_cb(void *ctx)
{
    (void)ctx;
    atomic_store(&s_save_flush_queued, false);
    while (atomic_exchange(&s_save_dirty, false)) {
        char b0[COMPANION_LUA_SAVE_SLOT_MAX + 1U] = {0};
        char b1[COMPANION_LUA_SAVE_SLOT_MAX + 1U] = {0};
        if (!lock_saves()) return;
        const bool ok = pack_saves_locked(b0, b1);
        unlock_saves();
        if (!ok) return;
        (void)xiaotai_setting_set_text(LUA_SAVE_SLOT0_NAME, b0);
        (void)xiaotai_setting_set_text(LUA_SAVE_SLOT1_NAME, b1);
    }
}

static void schedule_saves_flush(void)
{
    atomic_store(&s_save_dirty, true);
    if (xiaotai_on_owner()) {
        saves_flush_owner_cb(NULL);
        return;
    }
    if (!atomic_exchange(&s_save_flush_queued, true)) {
        if (xiaotai_run(saves_flush_owner_cb, NULL) != XIAOTAI_OK) {
            atomic_store(&s_save_flush_queued, false);
        }
    }
}

void companion_lua_saves_kick_flush(void)
{
    if (atomic_load(&s_save_dirty) && !atomic_load(&s_save_flush_queued)) {
        schedule_saves_flush();
    }
}

void companion_lua_saves_flush_owner(void)
{
    if (atomic_load(&s_save_dirty)) saves_flush_owner_cb(NULL);
}

void companion_lua_saves_read_slots(char *s0, size_t s0_cap, char *s1, size_t s1_cap)
{
    if (s0 && s0_cap) s0[0] = '\0';
    if (s1 && s1_cap) s1[0] = '\0';
    if (s0 && s0_cap) (void)xiaotai_setting_get_text(LUA_SAVE_SLOT0_NAME, s0, s0_cap);
    if (s1 && s1_cap) (void)xiaotai_setting_get_text(LUA_SAVE_SLOT1_NAME, s1, s1_cap);
}

size_t companion_lua_saves_count(void)
{
    size_t n = 0U;
    if (!lock_saves()) return 0U;
    for (size_t i = 0U; i < LUA_SAVE_ENTRIES_MAX; ++i) {
        if (s_saves[i].used) ++n;
    }
    unlock_saves();
    return n;
}

bool companion_lua_saves_load(const char *key, int32_t *value)
{
    if (!key || !value || !lock_saves()) return false;
    bool found = false;
    for (size_t i = 0U; i < LUA_SAVE_ENTRIES_MAX; ++i) {
        if (s_saves[i].used && strcmp(s_saves[i].key, key) == 0) {
            *value = s_saves[i].value;
            found = true;
            break;
        }
    }
    unlock_saves();
    return found;
}

bool companion_lua_saves_put(const char *key, int32_t value)
{
    if (!companion_lua_saves_valid_key(key) || !lock_saves()) return false;
    int idx = -1;
    int free_idx = -1;
    for (size_t i = 0U; i < LUA_SAVE_ENTRIES_MAX; ++i) {
        if (s_saves[i].used && strcmp(s_saves[i].key, key) == 0) {
            idx = (int)i;
            break;
        }
        if (!s_saves[i].used && free_idx < 0) free_idx = (int)i;
    }
    lua_save_entry_t prev = {0};
    bool had = false;
    if (idx >= 0) {
        if (s_saves[idx].value == value) {
            unlock_saves();
            return true;
        }
        prev = s_saves[idx];
        had = true;
        s_saves[idx].value = value;
    } else if (free_idx >= 0) {
        idx = free_idx;
        s_saves[idx].used = true;
        companion_copy(s_saves[idx].key, sizeof s_saves[idx].key, key);
        s_saves[idx].value = value;
    } else {
        unlock_saves();
        return false;
    }

    char b0[COMPANION_LUA_SAVE_SLOT_MAX + 1U];
    char b1[COMPANION_LUA_SAVE_SLOT_MAX + 1U];
    if (!pack_saves_locked(b0, b1)) {
        if (had) s_saves[idx] = prev;
        else memset(&s_saves[idx], 0, sizeof s_saves[idx]);
        unlock_saves();
        return false;
    }
    unlock_saves();
    schedule_saves_flush();
    return true;
}

void companion_lua_saves_clear(void)
{
    if (!lock_saves()) return;
    memset(s_saves, 0, sizeof s_saves);
    unlock_saves();
    schedule_saves_flush();
}

xiaotai_err_t companion_lua_saves_init(void)
{
    if (!companion_lua_saves_init_primitives()) return XIAOTAI_ERR_NO_MEM;
    if (lock_saves()) {
        memset(s_saves, 0, sizeof s_saves);
        unlock_saves();
    }
    atomic_store(&s_save_dirty, false);
    atomic_store(&s_save_flush_queued, false);

    static const xiaotai_setting_t slot0 = {
        .name = LUA_SAVE_SLOT0_NAME,
        .key = LUA_SAVE_SLOT0_KEY,
        .kind = XIAOTAI_SETTING_TEXT,
        .default_text = "",
    };
    static const xiaotai_setting_t slot1 = {
        .name = LUA_SAVE_SLOT1_NAME,
        .key = LUA_SAVE_SLOT1_KEY,
        .kind = XIAOTAI_SETTING_TEXT,
        .default_text = "",
    };
    xiaotai_err_t err = xiaotai_setting_register_text(&slot0, COMPANION_LUA_SAVE_SLOT_MAX);
    if (err != XIAOTAI_OK) return err;
    err = xiaotai_setting_register_text(&slot1, COMPANION_LUA_SAVE_SLOT_MAX);
    if (err != XIAOTAI_OK) return err;

    char s0[XIAOTAI_SETTING_TEXT_MAX] = {0};
    char s1[XIAOTAI_SETTING_TEXT_MAX] = {0};
    companion_lua_saves_read_slots(s0, sizeof s0, s1, sizeof s1);
    if (lock_saves()) {
        parse_saves_locked(s0);
        parse_saves_locked(s1);
        unlock_saves();
    }
    return XIAOTAI_OK;
}

void companion_lua_saves_reset(void)
{
    atomic_store(&s_save_dirty, false);
    atomic_store(&s_save_flush_queued, false);
    if (atomic_load(&s_save_lock_ready) && xiaotai_mutex_lock(&s_save_lock, XIAOTAI_WAIT_FOREVER)) {
        memset(s_saves, 0, sizeof s_saves);
        xiaotai_mutex_unlock(&s_save_lock);
    } else {
        memset(s_saves, 0, sizeof s_saves);
    }
}
