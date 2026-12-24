// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/terminal_wire.h"
#include "xiaotai/rtc_backend.h"
#include "xiaotai/terminal_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    xiaotai_rtc_backend_t backend;
    /* The source is borrowed until xt_link_stop. Read only at RTC login. */
    xiaotai_registration_source_t registration;
} XtLinkConfig;
int xt_link_start(const XtLinkConfig *config);
/* -ETIMEDOUT if the backend is still borrowed. Only process exit is safe. */
int xt_link_stop(void);

#ifdef __cplusplus
}
#endif
