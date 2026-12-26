// SPDX-License-Identifier: MIT
#pragma once
/* Components use their own default values on a CMake build without Kconfig. */
#define XIAOTAI_CONFIG_KCONFIG 0
#define XIAOTAI_CONFIG_UNSET(default_value) default_value
