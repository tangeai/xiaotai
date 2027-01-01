// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/err.h"

#if (defined(__GNUC__) || defined(__clang__)) && !defined(_WIN32)
#define LIVE_SERVICES_PRIVATE __attribute__((visibility("hidden")))
#else
#define LIVE_SERVICES_PRIVATE
#endif

/* Called by the owner after subscribing to link state and signal changes. */
LIVE_SERVICES_PRIVATE xiaotai_err_t live_services_subscribe(void);

#undef LIVE_SERVICES_PRIVATE
