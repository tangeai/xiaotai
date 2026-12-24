// SPDX-License-Identifier: MIT
#pragma once
/* Internal destinations. Network and business callers never borrow a decoder. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
int xt_ingest_audio(uint32_t generation, bool opus, uint32_t media_ms, const void *data, size_t size);
int xt_ingest_jpeg(uint32_t generation, uint32_t timestamp_ms, const void *data, size_t size);
