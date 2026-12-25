// SPDX-License-Identifier: MIT
#pragma once
#define VIDIOC_S_DQBUF_TIMEOUT 0x56001UL

int camera_csi_test_open(const char *path, int flags, ...);
int camera_csi_test_ioctl(int fd, unsigned long req, ...);
int camera_csi_test_close(int fd);

#ifndef CAMERA_CSI_TEST_NO_SYSCALL_REDIRECT
#define open(...) camera_csi_test_open(__VA_ARGS__)
#define ioctl(...) camera_csi_test_ioctl(__VA_ARGS__)
#define close(fd) camera_csi_test_close(fd)
#endif
