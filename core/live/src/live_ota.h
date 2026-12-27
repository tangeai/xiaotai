// SPDX-License-Identifier: MIT
#pragma once

#include "../include/xiaotai/live_provider.h"

bool live_ota_held_locked(void);
xiaotai_err_t live_ota_post_locked(const xiaotai_ui_request_t *req);
