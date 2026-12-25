// SPDX-License-Identifier: MIT
#pragma once

#if defined(__ELF__) && (defined(__GNUC__) || defined(__clang__))
#define IRAM_ATTR __attribute__((section("xiaotai_test_iram")))
#else
#define IRAM_ATTR
#endif
