// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
bool xt_linux_compatible(const char *names,size_t bytes);
int xt_linux_attach(void);
int xt_linux_mac(const char *interface,char out[18]);
int xt_linux_config_validate(const char *ca,const char *vqe);
int xt_linux_install_signals(void);
bool xt_linux_quit(void);
