// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/live_types.h"

/* Private to the composition root. Resolve callbacks without starting any service. */
xiaotai_err_t live_providers_resolve(xiaotai_live_providers_t *out);
