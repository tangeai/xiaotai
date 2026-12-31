// SPDX-License-Identifier: MIT
/* Declaration-only contract test for lua_ui_host_t::defer_refresh. */
#undef NDEBUG
#include "xiaotai/lua_ui.h"
#include "xiaotai/lua_ui.h"
#include <assert.h>
#include <stddef.h>

#ifdef __cplusplus
#include <type_traits>
#define CHECK(expr) static_assert((expr), #expr)
extern "C" {
#else
#define CHECK(expr) _Static_assert((expr), #expr)
#endif

typedef void (*defer_refresh_fn_t)(void *, lv_obj_t *, bool);

#ifdef __cplusplus
static_assert(std::is_same<decltype(lua_ui_host_t::defer_refresh), defer_refresh_fn_t>::value,
              "lua_ui_host_t::defer_refresh signature");
#else
CHECK(_Generic(((lua_ui_host_t *)0)->defer_refresh, defer_refresh_fn_t: 1, default: 0));
#endif

/* Freeze the existing lua_ui_host_t prefix so appending defer_refresh keeps
 * full layout and zero-initialization compatibility for existing callers. */
typedef struct {
    void *ctx;
    const lv_font_t *(*font)(void *ctx, lua_ui_font_t kind, int px);
    const lv_image_dsc_t *(*image)(void *ctx, const char *name);
    bool (*load)(void *ctx, const char *key, int32_t *value);
    void (*save)(void *ctx, const char *key, int32_t value);
    void (*log)(void *ctx, const char *text);
    void *(*alloc)(void *ctx, void *ptr, size_t size);
    uint64_t (*now_us)(void *ctx);
    const lua_ui_clips_t *clips;
    bool (*clock)(void *ctx, int64_t *local_s);
    lua_ui_chime_result_t (*chime)(void *ctx, lua_ui_chime_t kind);
    void (*chime_stop)(void *ctx);
    const uint32_t *stop;
    uint32_t memory_max, steps_max;
    uint32_t seed;
    bool touch;
    uint32_t keys;
    lua_ui_full_t full;
} lua_ui_host_prefix_t;

#define CHECK_PREFIX(field) CHECK(offsetof(lua_ui_host_t, field) == offsetof(lua_ui_host_prefix_t, field))
CHECK_PREFIX(ctx);
CHECK_PREFIX(font);
CHECK_PREFIX(image);
CHECK_PREFIX(load);
CHECK_PREFIX(save);
CHECK_PREFIX(log);
CHECK_PREFIX(alloc);
CHECK_PREFIX(now_us);
CHECK_PREFIX(clips);
CHECK_PREFIX(clock);
CHECK_PREFIX(chime);
CHECK_PREFIX(chime_stop);
CHECK_PREFIX(stop);
CHECK_PREFIX(memory_max);
CHECK_PREFIX(steps_max);
CHECK_PREFIX(seed);
CHECK_PREFIX(touch);
CHECK_PREFIX(keys);
CHECK_PREFIX(full);
CHECK(offsetof(lua_ui_host_t, defer_refresh) == sizeof(lua_ui_host_prefix_t));
CHECK(sizeof(lua_ui_host_t) == sizeof(lua_ui_host_prefix_t) + sizeof(defer_refresh_fn_t));

typedef struct {
    unsigned calls;
    lv_obj_t *last_holder;
    bool deferred;
} defer_spy_t;

static void spy_defer_refresh(void *ctx, lv_obj_t *holder, bool defer)
{
    defer_spy_t *spy = (defer_spy_t *)ctx;
    ++spy->calls;
    spy->last_holder = holder;
    spy->deferred = defer;
}

static const lv_font_t *dummy_font(void *ctx, lua_ui_font_t kind, int px)
{
    (void)ctx;
    (void)kind;
    (void)px;
    return NULL;
}

#ifdef __cplusplus
}
#endif

int main(void)
{
#ifdef __cplusplus
    constexpr lua_ui_host_t empty{};
    static_assert(empty.defer_refresh == nullptr, "zero-init must leave defer_refresh null");
#else
    const lua_ui_host_t empty = {0};
#endif
    assert(empty.ctx == NULL);
    assert(empty.font == NULL);
    assert(empty.full == LUA_UI_FULL_UNTOLD);
    assert(empty.defer_refresh == NULL);

#ifndef __cplusplus
    const lua_ui_host_t legacy = {.font = dummy_font};
    assert(legacy.font == dummy_font);
    assert(legacy.defer_refresh == NULL);
#endif

    defer_spy_t spy = {0, NULL, false};
    int holder_sentinel = 0;
    lv_obj_t *const holder = (lv_obj_t *)&holder_sentinel;
    lua_ui_host_t host = empty;
    host.ctx = &spy;
    host.font = dummy_font;
    host.defer_refresh = spy_defer_refresh;

    host.defer_refresh(host.ctx, holder, true);
    assert(spy.calls == 1U);
    assert(spy.last_holder == holder);
    assert(spy.deferred);

    host.defer_refresh(host.ctx, holder, false);
    assert(spy.calls == 2U);
    assert(spy.last_holder == holder);
    assert(!spy.deferred);
    return 0;
}
