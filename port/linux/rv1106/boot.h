// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
typedef struct {
    const char *state,*run,*interface,*ca;
    char private_dir[96];
    bool offline,self_test,check,recover;
} xt_boot_t;
int xt_boot_options(int argc,char **argv,xt_boot_t *options);
int xt_boot_finish(xt_boot_t *options,int status);
