// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/terminal_net.h"

/* Private exchange between the service workers and the RTC pump. Neither
 * caller retains a pointer into the store. A successful take transfers the
 * only copy, which the consumer wipes immediately after the transport call. */
struct XtTransportSecret {
    /* Authentication fingerprints and MQTT identifiers stay in their
     * channels. The RTC worker independently reads board registration. */
    xiaotai_cloud_service_identity identity;
    char endpoint[XT_C_ADDRESS];
    char peer[1024], token[8193], role[65];
    char server[1024], payload[1024];
};
void xt_secret_clear(XtTransportSecret *secret);
int xt_access_issue(uint64_t owner, uint32_t epoch, XtSessionKind kind, const char *room,
                    const XtTransportSecret *in, XtAccessRef *ref);
int xt_access_take(uint32_t epoch, XtAccessRef ref, XtSessionKind kind, const char *room,
                   XtTransportSecret *out);
void xt_access_revoke(uint64_t owner);
void xt_access_revoke_room(uint64_t owner, XtSessionKind kind, const char *room);
