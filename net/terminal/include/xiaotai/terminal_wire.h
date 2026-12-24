// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/terminal_net.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    XtSessionKind kind;
    const char *request, *device, *role, *room, *session;
} XtWireStart;
int xt_wire_start(const XtWireStart *cfg, char *out, size_t capacity);
int xt_wire_control(const XtWireStart *cfg, XtSessionAction action, const XtSessionMessage *reply,
                    char *out, size_t capacity);
int xt_wire_read(const XtWireStart *cfg, uint32_t word, const void *data, size_t size, XtSessionMessage *out);
int xt_wire_reject(const XtInvite *invite, const XtTransportSecret *secret, xiaotai_cloud_service_voip_reason reason, char *out, size_t capacity);

#ifdef __cplusplus
}
#endif
