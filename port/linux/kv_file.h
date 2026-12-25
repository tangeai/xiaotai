// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Linux-private compatibility for an existing single-record file. Configure
 * once on the startup thread before backend init. The binding and its names
 * must have static lifetime. The serialized KV worker owns all file I/O.
 * Decode fills one fixed-size record. Encode returns the length or zero on
 * failure. The codec borrows its arguments for the duration of the call. */
typedef struct {
    const char *space;
    const char *file;
    const char *key;
    size_t bytes;
    bool (*decode)(const char *text, size_t length, unsigned char *record);
    size_t (*encode)(const unsigned char *record, char *text, size_t capacity);
} xt_linux_record_t;

bool xt_linux_kv_map(const xt_linux_record_t *binding);

#ifdef __cplusplus
}
#endif
