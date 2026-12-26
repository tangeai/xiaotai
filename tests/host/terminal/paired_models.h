// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>

enum { TEST_AUDIO = 0, TEST_IMAGE = 1, TEST_VALID = 2 };
void pair_begin(unsigned invalid);
bool pair_active(unsigned slot);
unsigned pair_closes(unsigned slot);
unsigned pair_runs(unsigned slot);
unsigned pair_retries(unsigned slot);
