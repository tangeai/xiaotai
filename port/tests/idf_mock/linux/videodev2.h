// SPDX-License-Identifier: MIT
#pragma once
#include <sys/time.h>
enum { V4L2_BUF_TYPE_VIDEO_CAPTURE = 1, V4L2_MEMORY_USERPTR, V4L2_BUF_FLAG_ERROR, VIDIOC_QBUF, VIDIOC_DQBUF };
struct v4l2_buffer {
    uint32_t type, memory, flags, index, length, bytesused;
    struct timeval timestamp;
    union { unsigned long userptr; } m;
};
int mock_camera_ioctl(int fd, int request, struct v4l2_buffer *buffer);
#define ioctl mock_camera_ioctl
