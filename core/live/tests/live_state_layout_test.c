// SPDX-License-Identifier: MIT
#include "live_state_layout.h"
#include <stdio.h>

int main(void)
{
    const size_t *local = local_layout();
    printf("variant bytes headless=%zu local=%zu\n", sizeof(live_variant_t), local_variant_size());
    int mismatch = 0;
    for (size_t i = 0; i < sizeof layout / sizeof layout[0]; ++i) {
        printf("layout[%zu] headless=%zu local=%zu\n", i, layout[i], local[i]);
        if (layout[i] != local[i]) mismatch = 1;
    }
    return mismatch;
}
