// SPDX-License-Identifier: MIT
#pragma once
#include <fcntl.h>
#include <unistd.h>
#include "tinyusb.h"
#define VFS_TUSB_PATH_DEFAULT "/dev/tusb_cdc"
esp_err_t esp_vfs_tusb_cdc_register(int itf, const char *path);
esp_err_t esp_vfs_tusb_cdc_unregister(const char *path);
int fake_open(const char *path, int flags);
int fake_close(int fd);
#define open(path, flags) fake_open(path, flags)
#define close(fd) fake_close(fd)
