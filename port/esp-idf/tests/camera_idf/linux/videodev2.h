// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <sys/time.h>

#define V4L2_BUF_TYPE_VIDEO_CAPTURE 1U
#define V4L2_MEMORY_USERPTR 2U
#define V4L2_PIX_FMT_YUV420 0x32315559U
#define V4L2_FIELD_NONE 1U
#define V4L2_BUF_FLAG_ERROR 0x0040U

#define VIDIOC_QUERYCAP 0x56010UL
#define VIDIOC_G_FMT 0x56011UL
#define VIDIOC_S_FMT 0x56012UL
#define VIDIOC_REQBUFS 0x56013UL
#define VIDIOC_QUERYBUF 0x56014UL
#define VIDIOC_QBUF 0x56015UL
#define VIDIOC_DQBUF 0x56016UL
#define VIDIOC_STREAMON 0x56017UL
#define VIDIOC_STREAMOFF 0x56018UL

struct v4l2_capability {
    uint32_t capabilities;
};

struct v4l2_pix_format {
    uint32_t width;
    uint32_t height;
    uint32_t pixelformat;
    uint32_t field;
    uint32_t sizeimage, bytesperline;
};

struct v4l2_format {
    uint32_t type;
    union {
        struct v4l2_pix_format pix;
    } fmt;
};

struct v4l2_requestbuffers {
    uint32_t count;
    uint32_t type;
    uint32_t memory;
};

struct v4l2_buffer {
    uint32_t index;
    uint32_t type;
    uint32_t bytesused;
    uint32_t flags;
    uint32_t sequence;
    struct timeval timestamp;
    uint32_t memory;
    union {
        unsigned long userptr;
    } m;
    uint32_t length;
};
