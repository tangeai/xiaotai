// SPDX-License-Identifier: MIT
/* LVGL 9 custom allocator for the application-owned renderer. No separate pool. */
#include "lvgl.h"
#include "render_context.h"

#if LV_USE_STDLIB_MALLOC == LV_STDLIB_CUSTOM
void lv_mem_init(void) {}
void lv_mem_deinit(void) {}
lv_mem_pool_t lv_mem_add_pool(void *ptr, size_t size) { (void)ptr; (void)size; return NULL; }
void lv_mem_remove_pool(lv_mem_pool_t pool) { (void)pool; }
void *lv_malloc_core(size_t size) { return xt_ui_alloc(size); }
void *lv_realloc_core(void *ptr, size_t size) { return xt_ui_resize(ptr, size); }
void lv_free_core(void *ptr) { xt_ui_free(ptr); }
void lv_mem_monitor_core(lv_mem_monitor_t *m) { if (m) *m = (lv_mem_monitor_t){0}; }
lv_result_t lv_mem_test_core(void) { return LV_RESULT_OK; }
#endif
