// SPDX-License-Identifier: MIT
/* Supply debounced edges to the actual product gesture dispatcher. */
#undef NDEBUG
#include <assert.h>
#include "headless_key.h"
#include "xiaotai/ui_contract.h"
#include "xiaotai_product_policy_gen.h"

static uint32_t edge;
static xiaotai_err_t next_edge(xiaotai_live_input_t *input)
{
    input->keys = edge;
    return XIAOTAI_OK;
}

void guide_double_click(void)
{
    static uint32_t now = 3000;
    static headless_key_t key;
    const xiaotai_live_display_t input = {
        .poll = next_edge, .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN,
    };
    for (unsigned i = 0; i < 4; ++i) {
        edge = i % 2 ? XIAOTAI_LIVE_KEY_RELEASED : XIAOTAI_LIVE_KEY_PRESSED;
        xiaotai_err_t rc = headless_key_poll(&key, &g_xiaotai_product_policy.interaction, &input, now, false);
        assert(!rc);
        now += 100;
    }
}
