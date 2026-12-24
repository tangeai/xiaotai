// SPDX-License-Identifier: MIT
#pragma once
#include <components/bk_camera_ctlr_types.h>

avdk_err_t bk_camera_dvp_ctlr_new(bk_camera_ctlr_handle_t *handle, bk_dvp_ctlr_config_t *cfg);
avdk_err_t bk_camera_open(bk_camera_ctlr_handle_t handle);
avdk_err_t bk_camera_close(bk_camera_ctlr_handle_t handle);
avdk_err_t bk_camera_delete(bk_camera_ctlr_handle_t handle);
avdk_err_t bk_camera_ioctl(bk_camera_ctlr_handle_t handle, uint32_t cmd, void *arg);
