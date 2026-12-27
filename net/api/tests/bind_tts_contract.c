// SPDX-License-Identifier: MIT
#define CHECK _Static_assert
#define CHECK_TYPE(expr, type) _Static_assert(_Generic((expr), type: 1, default: 0), #expr)
#include "bind_tts_contract.h"

int main(void) { return 0; }
