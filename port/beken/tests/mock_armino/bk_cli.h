// SPDX-License-Identifier: MIT
#pragma once
/* Minimal mock of bk_avdk_smp 398cab28 ap/components/bk_cli/include/bk_private/bk_cli.h. */
#include <stdbool.h>
#include <stdint.h>

struct cli_command {
    const char *name;
    const char *help;
    void (*function)(char *pcWriteBuffer, int xWriteBufferLen, int argc, char **argv);
};

int cli_register_command(const struct cli_command *command);
int cli_unregister_command(const struct cli_command *command);
int cli_register_commands(const struct cli_command *commands, int num_commands);
int cli_unregister_commands(const struct cli_command *commands, int num_commands);
