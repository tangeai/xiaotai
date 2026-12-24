// SPDX-License-Identifier: MIT
#include "xiaotai/runtime.h"
#include "xiaotai/port/os.h"

static void serve(const xiaotai_entry_options_t *options,
                  const xiaotai_entry_module_t *const *modules, size_t count)
{
    while (!options->quit()) {
        unsigned delay = 25;
        for (size_t i = 0; i < count; ++i) {
            if (!modules[i]->poll) continue;
            unsigned next = modules[i]->poll();
            if (next == XIAOTAI_RUNTIME_DONE) return;
            if (next < delay) delay = next;
        }
        xiaotai_delay_ms(delay ? delay : 1);
    }
}

int xiaotai_runtime_run(const xiaotai_entry_options_t *options,
                        const xiaotai_entry_module_t *const *modules, size_t count)
{
    if (!options || !modules || !count || !options->quit) return 78;
    int (*recover)(void) = NULL;
    xiaotai_entry_command_t command = NULL;
    for (size_t i = 0; i < count; ++i) {
        const xiaotai_entry_module_t *m = modules[i];
        if (!m || (command && m->command) || (recover && m->recover)) return 78;
        if (m->command) command = m->command;
        if (m->recover) recover = m->recover;
    }
    if (options->recover) return recover ? recover() : 78;
    if (command && !options->probe && (!options->listen || !options->disconnect)) return 78;

    xiaotai_runtime_t context = {.options = options};
    size_t ready = 0;
    int rc = 0;
    for (; ready < count; ++ready) {
        const xiaotai_entry_module_t *m = modules[ready];
        if (m->start && (rc = m->start(&context)) != 0) break;
    }
    if (!rc && !options->probe) {
        if (command) rc = options->listen(command);
        if (!rc) {
            serve(options, modules, count);
            if (command) options->disconnect();
        }
    }
    while (ready) {
        const xiaotai_entry_module_t *m = modules[--ready];
        if (m->stop && m->stop()) return 75;
    }
    return rc;
}
