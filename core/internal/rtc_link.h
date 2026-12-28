// SPDX-License-Identifier: MIT
#pragma once
/* Shared desired state and owner events for call and intercom. */
#include "xiaotai/cloud_service.h"
#include "xiaotai/framework.h"

typedef struct {
    xiaotai_cloud_service_session *session;
    uint64_t generation;
    xiaotai_cloud_service_access_ref ref;
    bool dial, room, ready, connected, mic, key;
} cloud_link;

xiaotai_err_t cloud_link_begin(cloud_link *link);
void cloud_link_update(const cloud_link *link);
void cloud_link_end(cloud_link *link);
#define LINK_FAILED "business.cloud.link_failed"
#define ROOM_JOINED "intercom.cloud.joined"
