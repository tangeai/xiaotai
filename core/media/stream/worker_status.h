// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/media_control.h"
#include <errno.h>

/* Detailed platform and codec errors stay on the worker. */
static inline xiaotai_media_status_t worker_status(int rc)
{
    if (!rc) return XIAOTAI_MEDIA_OK;
    if (rc == -EINVAL) return XIAOTAI_MEDIA_INVALID;
    if (rc == -ENOMEM) return XIAOTAI_MEDIA_NO_MEMORY;
    if (rc == -EBUSY || rc == -EAGAIN) return XIAOTAI_MEDIA_BUSY;
    if (rc == -EALREADY || rc == -ESTALE || rc == -ESHUTDOWN) return XIAOTAI_MEDIA_STATE;
    if (rc == -ENOTSUP || rc == -ENODEV) return XIAOTAI_MEDIA_UNSUPPORTED;
    if (rc == -ETIMEDOUT) return XIAOTAI_MEDIA_TIMEOUT;
    return XIAOTAI_MEDIA_IO;
}
