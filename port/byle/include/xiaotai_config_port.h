// SPDX-License-Identifier: MIT
#pragma once
/* BR28 has no Kconfig. Use the component defaults unless explicitly set
 * at compile time, including the KV worker's slot and stack budgets. */
#define XIAOTAI_CONFIG_KCONFIG 0
#define XIAOTAI_CONFIG_UNSET(default_value) default_value
