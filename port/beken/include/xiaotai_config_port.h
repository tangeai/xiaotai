// SPDX-License-Identifier: MIT
#pragma once
/* xiaotai/config.h on Beken BK7258 (Armino SMP): options come from Kconfig
 * (sdkconfig.h). Unset boolean options evaluate to 0. */
#include "sdkconfig.h"

#define XIAOTAI_CONFIG_KCONFIG 1
#define XIAOTAI_CONFIG_UNSET(default_value) 0
