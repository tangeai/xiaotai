// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/live_provider.h"

/* Observe the business owner's accepted link during a busy network snapshot
 * and replace its book independently of the paused refresh worker. */
typedef struct {
    void (*ai_listening)(uint64_t generation);
    bool (*net_connected)(void);
    xiaotai_err_t (*set_contacts)(const xiaotai_cloud_service_contact *, size_t);
} live_start_fixture_t;

extern const live_start_fixture_t live_start_fixture;
