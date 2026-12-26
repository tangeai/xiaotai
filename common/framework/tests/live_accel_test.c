// SPDX-License-Identifier: MIT
/* Host regression test for common/framework/src/live_accel.c (P2-2):
 *   - Rejects registration while xiaotai_framework_active() is true without
 *     altering existing bindings.
 *   - Safe clear/get semantics for NULL and zeroed callbacks.
 *   - Concurrent register/get never observes a torn (fill, blit, ctx) triple. */
#include "xiaotai/live_assembly.h"
#include "xiaotai/port/atomic.h"

#undef NDEBUG
#include <assert.h>
#include <pthread.h>
#include <stdio.h>

static atomic_bool s_active = false;
bool __wrap_xiaotai_framework_active(void)
{
    return atomic_load_explicit(&s_active, memory_order_acquire);
}

static int fill_a(void *ctx, const xiaotai_ui_surface_buffer_t *dst,
                  const xiaotai_ui_surface_rect_t *r, uint32_t color)
{
    (void)ctx; (void)dst; (void)r; (void)color;
    return XIAOTAI_UI_SURFACE_OK;
}
static int blit_a(void *ctx, const xiaotai_ui_surface_buffer_t *src,
                  const xiaotai_ui_surface_rect_t *sr, const xiaotai_ui_surface_buffer_t *dst,
                  const xiaotai_ui_surface_rect_t *dr, uint8_t rot)
{
    (void)ctx; (void)src; (void)sr; (void)dst; (void)dr; (void)rot;
    return XIAOTAI_UI_SURFACE_OK;
}
static int fill_b(void *ctx, const xiaotai_ui_surface_buffer_t *dst,
                  const xiaotai_ui_surface_rect_t *r, uint32_t color)
{
    (void)ctx; (void)dst; (void)r; (void)color;
    return XIAOTAI_UI_SURFACE_OK;
}
static int blit_b(void *ctx, const xiaotai_ui_surface_buffer_t *src,
                  const xiaotai_ui_surface_rect_t *sr, const xiaotai_ui_surface_buffer_t *dst,
                  const xiaotai_ui_surface_rect_t *dr, uint8_t rot)
{
    (void)ctx; (void)src; (void)sr; (void)dst; (void)dr; (void)rot;
    return XIAOTAI_UI_SURFACE_OK;
}

static int s_ctx_a, s_ctx_b;
static atomic_bool s_stop = false;

static void *writer_thread(void *arg)
{
    (void)arg;
    const xiaotai_ui_surface_accel_t a = {.fill = fill_a, .blit = blit_a};
    const xiaotai_ui_surface_accel_t b = {.fill = fill_b, .blit = blit_b};
    for (unsigned i = 0U; i < 4000U; ++i) {
        if ((i % 3U) == 0U) {
            assert(xiaotai_live_accel_register(&a, &s_ctx_a) == XIAOTAI_OK);
        } else if ((i % 3U) == 1U) {
            assert(xiaotai_live_accel_register(&b, &s_ctx_b) == XIAOTAI_OK);
        } else {
            assert(xiaotai_live_accel_register(NULL, NULL) == XIAOTAI_OK);
        }
    }
    atomic_store_explicit(&s_stop, true, memory_order_release);
    return NULL;
}

int main(void)
{
    xiaotai_ui_surface_accel_t got = {.fill = fill_a, .blit = blit_a};
    void *got_ctx = &s_ctx_a;

    assert(!xiaotai_live_accel_get(NULL, NULL));
    assert(!xiaotai_live_accel_get(NULL, &got_ctx));
    assert(got_ctx == NULL);
    got_ctx = &s_ctx_a;
    assert(!xiaotai_live_accel_get(&got, &got_ctx));
    assert(got.fill == NULL && got.blit == NULL && got_ctx == NULL);

    /* Register while inactive succeeds and copies *accel by value without retaining caller pointer. */
    xiaotai_ui_surface_accel_t a = {.fill = fill_a, .blit = blit_a};
    const xiaotai_ui_surface_accel_t b = {.fill = fill_b, .blit = blit_b};
    assert(xiaotai_live_accel_register(&a, &s_ctx_a) == XIAOTAI_OK);
    a.fill = NULL;
    a.blit = NULL;
    assert(xiaotai_live_accel_get(&got, &got_ctx));
    assert(got.fill == fill_a && got.blit == blit_a && got_ctx == &s_ctx_a);
    assert(xiaotai_live_accel_get(&got, NULL));
    assert(got.fill == fill_a && got.blit == blit_a);
    /* get(NULL, &got_ctx) zeroes *out_ctx even when bound. */
    got_ctx = &s_ctx_b;
    assert(!xiaotai_live_accel_get(NULL, &got_ctx));
    assert(got_ctx == NULL);

    /* Re-register while inactive overwrites prior binding. */
    assert(xiaotai_live_accel_register(&b, &s_ctx_b) == XIAOTAI_OK);
    assert(xiaotai_live_accel_get(&got, &got_ctx));
    assert(got.fill == fill_b && got.blit == blit_b && got_ctx == &s_ctx_b);
    a.fill = fill_a;
    a.blit = blit_a;
    assert(xiaotai_live_accel_register(&a, &s_ctx_a) == XIAOTAI_OK);
    assert(xiaotai_live_accel_get(&got, &got_ctx));
    assert(got.fill == fill_a && got.blit == blit_a && got_ctx == &s_ctx_a);

    /* While framework is active, register & clear MUST fail with INVALID_STATE and keep old binding. */
    atomic_store_explicit(&s_active, true, memory_order_release);
    assert(xiaotai_live_accel_register(&b, &s_ctx_b) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_live_accel_register(NULL, NULL) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_live_accel_get(&got, &got_ctx));
    assert(got.fill == fill_a && got.blit == blit_a && got_ctx == &s_ctx_a);

    /* Inactive again: empty struct (even with non-NULL ctx) clears binding and zeroes stored ctx. */
    atomic_store_explicit(&s_active, false, memory_order_release);
    const xiaotai_ui_surface_accel_t empty = {0};
    assert(xiaotai_live_accel_register(&empty, &s_ctx_b) == XIAOTAI_OK);
    got_ctx = &s_ctx_b;
    assert(!xiaotai_live_accel_get(&got, &got_ctx));
    assert(got.fill == NULL && got.blit == NULL && got_ctx == NULL);

    /* NULL accel (even with non-NULL ctx) also clears binding and zeroes stored ctx. */
    assert(xiaotai_live_accel_register(&a, &s_ctx_a) == XIAOTAI_OK);
    assert(xiaotai_live_accel_register(NULL, &s_ctx_b) == XIAOTAI_OK);
    got_ctx = &s_ctx_a;
    assert(!xiaotai_live_accel_get(&got, &got_ctx));
    assert(got.fill == NULL && got.blit == NULL && got_ctx == NULL);

    /* Concurrent register + get stress: every observed snapshot must be internally consistent. */
    pthread_t th;
    assert(pthread_create(&th, NULL, writer_thread, NULL) == 0);
    while (!atomic_load_explicit(&s_stop, memory_order_acquire)) {
        xiaotai_ui_surface_accel_t snap = {0};
        void *ctx = NULL;
        if (xiaotai_live_accel_get(&snap, &ctx)) {
            const bool is_a = (snap.fill == fill_a && snap.blit == blit_a && ctx == &s_ctx_a);
            const bool is_b = (snap.fill == fill_b && snap.blit == blit_b && ctx == &s_ctx_b);
            assert(is_a || is_b);
        } else {
            assert(snap.fill == NULL && snap.blit == NULL && ctx == NULL);
        }
    }
    assert(pthread_join(th, NULL) == 0);
    assert(xiaotai_live_accel_register(NULL, NULL) == XIAOTAI_OK);

    puts("framework_live_accel: ok");
    return 0;
}
