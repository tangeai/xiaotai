// SPDX-License-Identifier: MIT
#include "render_context.h"
#include "xiaotai_mem_host.h"
#undef NDEBUG
#include <assert.h>
#include <stdio.h>

int main(void)
{
    assert(xt_render_bind());
    assert(xt_render_is_current());
    uint64_t first = ui_platform_millis();
    assert(ui_platform_millis() >= first);

    xiaotai_mem_host_clear();
    xiaotai_mem_host_ledger_start();
    xt_surface_free(NULL);
    assert(!xt_surface_pixels(0, 4));
    assert(!xt_surface_pixels(1, 0));
    assert(!xt_surface_pixels(SIZE_MAX / 4 + 1, 4));
    assert(!xiaotai_mem_host_allocations());
    xiaotai_mem_host_fail_nth(1);
    assert(!xt_surface_pixels(13, sizeof(uint32_t)));
    assert(!xiaotai_mem_host_fail_pending());
    assert(!xiaotai_mem_host_outstanding());

    uint32_t *pixels = xt_surface_pixels(13, sizeof(*pixels));
    assert(pixels && (uintptr_t)pixels % _Alignof(uint32_t) == 0);
    xiaotai_mem_host_ledger_entry_t entry;
    size_t count;
    assert(xiaotai_mem_host_ledger_snapshot(&entry, 1, &count));
    assert(count == 1 && entry.kind == XIAOTAI_MEM_BULK && entry.bytes == 13 * sizeof(*pixels));
    for (unsigned i = 0; i < 13; ++i) assert(!pixels[i]);
    xt_surface_free(pixels);
    assert(!xiaotai_mem_host_outstanding());
    puts("UI surface: ownership, overflow, allocation failure, zeroed pixels and release passed");
}
