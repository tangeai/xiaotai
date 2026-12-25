// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "process.h"
bool xt_linux_compatible(const char *names,size_t bytes);
int xt_linux_attach(void);
