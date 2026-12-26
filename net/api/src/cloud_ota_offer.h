// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/cloud_ota.h"

xiaotai_cloud_ota_result cloud_ota_validate(const xiaotai_cloud_ota_query_fields *in);
bool cloud_ota_https_url(const char *url);

typedef struct {
    int64_t unix_s;
    uint32_t ttl_s;
} OtaExpiry;

/* Only AVAILABLE produces metadata and a private URL. The session must
 * authorize its origin before assigning a reference and generation. */
xiaotai_cloud_ota_result cloud_ota_parse(const xiaotai_cloud_ota_query_fields *in,
                                        const char *json, size_t size,
                                        xiaotai_cloud_ota_candidate *out,
                                        char *url, size_t capacity, OtaExpiry *expiry);
