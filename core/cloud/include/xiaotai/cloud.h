// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/cloud_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Offline diagnostics only. Borrow the service's bounded configuration and
 * profile for the duration of the call. No live identity or session needed. */
typedef xiaotai_cloud_service_session_options xiaotai_cloud_options_t;
typedef xiaotai_cloud_service_profile_fields xiaotai_cloud_profile_t;
typedef xiaotai_cloud_service_selftest_result xiaotai_cloud_report_t;

/* [worker] NULL device selects the sample configuration. An optional separate
 * call configuration is checked at the contacts stage. On failure inspect the
 * completed stages in out. The service owns and clears its scratch space. */
xiaotai_err_t xiaotai_cloud_selftest(const xiaotai_cloud_options_t *device,
                                     const xiaotai_cloud_options_t *call,
                                     const xiaotai_cloud_profile_t *profile,
                                     xiaotai_cloud_report_t *out);

#ifdef __cplusplus
}
#endif
