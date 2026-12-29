// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/product_policy.h"

/* Select immutable fixtures between replays, before starting the module. */
extern const xiaotai_product_policy_t *fixture_policy;
#define g_xiaotai_product_policy (*fixture_policy)
