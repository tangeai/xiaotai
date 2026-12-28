// SPDX-License-Identifier: MIT
#include "live_state_layout.h"

const size_t *local_layout(void) { return layout; }
size_t local_variant_size(void) { return sizeof(live_variant_t); }
