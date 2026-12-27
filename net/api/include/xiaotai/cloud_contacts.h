// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/cloud_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Borrowed view of caller storage. Zero denotes an empty list. Totals
 * include accepted entries beyond capacity. Counters saturate at UINT16_MAX. */
typedef struct xiaotai_cloud_contacts {
    const xiaotai_cloud_service_contact *items;
    uint16_t count;
    uint16_t devices;
    uint16_t wechat;
    uint16_t skipped;
    uint16_t dropped;
} xiaotai_cloud_contacts;

/* [worker] Synchronously decode length bytes without session state or I/O.
 * Input is borrowed until return. Use disjoint buffers per concurrent call.
 * OK returns a view of storage in service order, valid until storage changes.
 * Skip malformed entries, unknown sources and duplicate (source,id) pairs
 * already stored. Count excess valid entries as dropped. INVALID_ARG for
 * NULL pointers or zero capacity, INVALID_SIZE for capacity above UINT16_MAX
 * or decoder limits, INVALID_RESPONSE for a malformed or unsuccessful list.
 * On failure clear *out when supplied and ignore storage contents. */
xiaotai_err_t xiaotai_cloud_contacts_decode(const char *text, size_t length,
                                            xiaotai_cloud_service_contact *storage, size_t capacity,
                                            xiaotai_cloud_contacts *out);

#ifdef __cplusplus
}
#endif
