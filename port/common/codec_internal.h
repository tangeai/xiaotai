// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/codec.h"

#define CODEC_LIMIT (2U * 1024U * 1024U)
const xiaotai_chip_cap_t *codec_query(void);
