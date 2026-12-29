// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/product_policy.h"

/* Selected before framework start and immutable for that boot. */
extern const xiaotai_product_policy_t *test_product;
#define g_xiaotai_product_policy (*test_product)
