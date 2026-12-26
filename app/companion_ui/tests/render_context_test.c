// SPDX-License-Identifier: MIT
#include "render_context.h"
#include "xiaotai/port/mem.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int fail;
void *__real_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size);
void *__wrap_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size)
{
    assert(kind == XIAOTAI_MEM_BULK);
    return fail ? NULL : __real_xiaotai_mem_alloc(kind, size);
}
int main(void)
{
    assert(xt_render_bind());
    assert(xt_render_is_current());
    uint64_t first = ui_platform_millis();
    assert(ui_platform_millis() >= first);
    xt_ui_free(NULL);
    assert(!xt_ui_alloc(SIZE_MAX));
    unsigned char *p = xt_ui_resize(NULL, 13);
    assert(p && (uintptr_t)p % _Alignof(max_align_t) == 0);
    memset(p, 0xa5, 13);
    assert(!xt_ui_resize(p, SIZE_MAX));
    fail = 1;
    assert(!xt_ui_resize(p, 71));
    assert(p[0] == 0xa5 && p[12] == 0xa5);
    fail = 0;
    p = xt_ui_resize(p, 71);
    assert(p && p[12] == 0xa5);
    p = xt_ui_resize(p, 4);
    assert(p && p[3] == 0xa5);
    assert(!xt_ui_resize(p, 0));
    puts("UI allocator: alignment, overflow, allocation failure, resize and release passed");
}
