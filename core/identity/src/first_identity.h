// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/identity.h"

/* Private to the business layer. Blocking, idle worker only. A matching
 * durable record is reused. INVALID_RESPONSE means a different identity. */
xiaotai_err_t first_identity_install(const xiaotai_identity_t *candidate);
bool first_identity_equal(const xiaotai_identity_t *a, const xiaotai_identity_t *b);
