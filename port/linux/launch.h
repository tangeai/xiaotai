// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Optional process entry contract. The port owns arguments, exclusive access,
 * the shutdown signal and local I/O. Application assembly is opaque to it. */
typedef int (*xiaotai_entry_command_t)(const char *,int32_t,char *,size_t);

typedef struct {
    const char *fingerprint;
    const char *station, *state_dir, *run_dir;
    bool offline, probe, recover, portrait;
    int (*restore)(void);
    bool (*quit)(void);
    int (*listen)(xiaotai_entry_command_t handler);
    void (*disconnect)(void);
} xiaotai_entry_options_t;
/* The port lends the options to one synchronous application invocation. */
typedef int xiaotai_entry_fn(const xiaotai_entry_options_t *options);
int xiaotai_port_launch(int argc, char **argv, xiaotai_entry_fn *run);

#ifdef __cplusplus
}
#endif
