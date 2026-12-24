// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Optional process entry contract. The port owns arguments, exclusive access,
 * the shutdown signal and local I/O. It cannot inspect or select the modules. */
typedef struct xiaotai_entry_module xiaotai_entry_module_t;
typedef int (*xiaotai_entry_command_t)(const char *,long,char *,size_t);
/* Optional identifier registered by this board for duplicate detection.
 * The source lives until run returns. read returns zero with a NUL-terminated
 * value (empty if none), or an error. It must never truncate. */
typedef struct {
    const void *context;
    int (*read)(const void *context, char *dst, size_t capacity);
} xiaotai_registration_source_t;

typedef struct {
    const char *state_dir, *run_dir, *interface_name, *fingerprint;
    bool offline, probe, recover;
    bool (*quit)(void);
    int (*listen)(xiaotai_entry_command_t handler);
    void (*disconnect)(void);
    xiaotai_registration_source_t registration;
} xiaotai_entry_options_t;
typedef int xiaotai_entry_fn(const xiaotai_entry_options_t *options,
                             const xiaotai_entry_module_t *const *modules, size_t count);
/* Options and the immutable module array are borrowed until run returns. */
int xiaotai_port_launch(int argc, char **argv, xiaotai_entry_fn *run,
                        const xiaotai_entry_module_t *const *modules, size_t count);

#ifdef __cplusplus
}
#endif
