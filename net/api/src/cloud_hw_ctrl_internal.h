// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/cloud_hw_ctrl.h"

xiaotai_err_t cloud_hw_default_ack(const xiaotai_hw_ctrl_cmd_t *cmd, char *buf, size_t cap, size_t *len);
const char *cloud_hw_action_name(xiaotai_hw_ctrl_action_t action);
