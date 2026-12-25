// SPDX-License-Identifier: MIT
#include "xiaotai/port/entry.h"

/* One linked application. The port admits the process before startup. */
extern xiaotai_entry_fn xt_companion_run;

int main(int argc, char **argv)
{
    return xiaotai_port_launch(argc, argv, xt_companion_run);
}
