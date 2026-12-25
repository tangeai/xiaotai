// SPDX-License-Identifier: MIT
#include "xiaotai/task_scope.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>

static void work(void *arg)
{
    assert(xiaotai_signal_take(arg, 5000));
}

int main(void)
{
    xiaotai_task_scope_t *s = NULL;
    xiaotai_signal_t gate;
    assert(xiaotai_signal_init(&gate) == XIAOTAI_OK);
    const xiaotai_task_config_t cfg = {
        .name = "test_scope", .entry = work, .arg = &gate,
        .priority = 5, .core = XIAOTAI_CORE_ANY,
        .stack = XIAOTAI_MEM_INTERNAL, .stack_bytes = 256u * 1024u,
    };
    assert(xiaotai_scope_start(NULL, &cfg) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_scope_wait(NULL, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_scope_start(&s, NULL) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_task_config_t invalid = cfg;
    invalid.entry = NULL;
    assert(xiaotai_scope_start(&s, &invalid) == XIAOTAI_ERR_INVALID_ARG && !s);
    invalid = cfg;
    invalid.name = NULL;
    assert(xiaotai_scope_start(&s, &invalid) == XIAOTAI_ERR_INVALID_ARG && !s);
    assert(xiaotai_scope_wait(&s, 0) == XIAOTAI_OK);
    for (unsigned i = 0; i < 32; ++i) {
        assert(xiaotai_scope_start(&s, &cfg) == XIAOTAI_OK);
        assert(xiaotai_scope_start(&s, &cfg) == XIAOTAI_ERR_INVALID_STATE);
        assert(xiaotai_scope_wait(&s, XIAOTAI_WAIT_FOREVER) == XIAOTAI_ERR_INVALID_ARG);
        assert(xiaotai_scope_wait(&s, i ? 0 : 1) == XIAOTAI_ERR_TIMEOUT && s);
        xiaotai_signal_give(&gate);
        assert(xiaotai_scope_wait(&s, 5000) == XIAOTAI_OK && !s);
        assert(xiaotai_scope_wait(&s, 0) == XIAOTAI_OK);
    }
    xiaotai_signal_deinit(&gate);
    puts("scopes: timed-out tasks retain their payload until completion");
    return 0;
}
