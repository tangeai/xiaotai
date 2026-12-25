// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/terminal_service.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct XtTransportSecret XtTransportSecret;

typedef struct {
    char device[XT_C_ADDRESS], call[XT_C_ADDRESS], ai[XT_C_ADDRESS], voip[XT_C_ADDRESS];
    char mqtt[XT_C_ADDRESS], rtc[XT_C_ADDRESS], recognition[XT_C_ADDRESS];
} XtEndpoints;
typedef struct {
    const char *discovery_url, *chip, *board, *version;
    int camera_rotation, screen_width, screen_height;
} XtCloudConfig;
int xt_cloud_start(const XtCloudConfig *config);
void xt_cloud_stop(void);
/* The protocol parser can be run independently against recorded fixtures. */
int xt_endpoints_read(const char *data, size_t size, XtEndpoints *out);
/* Match every alias before the screen's count limit or ID deduplication.
 * The business owner decides whether the result permits an outgoing call. */
int xt_cloud_search(XtCloudOp op, const char *data, size_t size, const char *query, XtCloudEvent *out);
int xt_cloud_decode(XtCloudOp op, const char *data, size_t size, XtCloudEvent *out, XtTransportSecret *secret);
int xt_notice_read(const char *data, size_t size, XtCloudEvent *out, XtTransportSecret *secret);

#ifdef __cplusplus
}
#endif
