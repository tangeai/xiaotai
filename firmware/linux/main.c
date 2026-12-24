// SPDX-License-Identifier: MIT
/* The build selects the three providers. Only the process launch ABI is
 * visible here. No provider is started before the port admits the process. */
#include "xiaotai/port/entry.h"

extern xiaotai_entry_fn xiaotai_runtime_run;
extern const xiaotai_entry_module_t xt_hardware_entry;
extern const xiaotai_entry_module_t xt_terminal_entry;
extern const xiaotai_entry_module_t xt_interface_entry;

int main(int argc, char **argv)
{
    static const xiaotai_entry_module_t *const modules[] = {
        &xt_hardware_entry, &xt_terminal_entry, &xt_interface_entry
    };
    return xiaotai_port_launch(argc, argv, xiaotai_runtime_run,
                               modules, sizeof(modules) / sizeof(modules[0]));
}
