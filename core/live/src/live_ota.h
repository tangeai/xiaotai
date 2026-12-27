// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/cloud_ota.h"
#include "xiaotai/ota_writer.h"
#include "xiaotai/ui_contract.h"

/* The assembly lends its session until stop has drained the workers. */
void live_ota_start(xiaotai_cloud_service_session *session, const xiaotai_ota_writer_t *writer,
                    const xiaotai_ota_observer_t *observer,
                    const xiaotai_cloud_ota_query_fields *local);
void live_ota_stop(void);

bool live_ota_held_locked(void);
xiaotai_err_t live_ota_post_locked(const xiaotai_ui_request_t *req);
