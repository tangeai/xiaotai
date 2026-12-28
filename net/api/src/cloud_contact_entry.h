// SPDX-License-Identifier: MIT
#pragma once
#include "feature_defaults.h"
#include "xiaotai/cloud_contacts.h"
#include "xiaotai/json_view.h"
#include "cloud_utf8.h"
#include "cloud_peer_video.h"
#include <string.h>

/* Shared by the stateless decoder and the service's route-aware reader. */
static inline bool cloud_contact_entry(xiaotai_json_view_t item, xiaotai_cloud_service_contact *c)
{
    xiaotai_json_view_t value;
    if (!xiaotai_json_view_get(&item, "type", &value)) return false;
    if (xiaotai_json_view_equals(&value, "device"))
        c->source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE;
#if XIAOTAI_FEATURE_WECHAT
    else if (xiaotai_json_view_equals(&value, "voip"))
        c->source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT;
#endif
    else
        return false;
    if (!xiaotai_json_view_get(&item, "device_id", &value) ||
        xiaotai_json_view_string(&value, c->id, sizeof c->id, NULL) || !*c->id || !cloud_utf8(c->id))
        return false;
    if (xiaotai_json_view_get(&item, "number", &value)) {
        if (xiaotai_json_view_string(&value, c->number, sizeof c->number, NULL)) return false;
        const char *digits = c->number + (c->number[0] == '+');
        if (!*digits) return false;
        for (; *digits; ++digits)
            if (*digits < '0' || *digits > '9') return false;
    }
    static const char *const names[] = {"remark", "name", "device_name"};
    for (size_t i = 0; i < 3; ++i) {
        char name[257];
        size_t len;
        if (!xiaotai_json_view_get(&item, names[i], &value) ||
            xiaotai_json_view_string(&value, name, sizeof name, &len) || !len || !cloud_utf8(name))
            continue;
        if (len >= sizeof c->name) {
            len = sizeof c->name - 1;
            while (((unsigned char)name[len] & 0xc0) == 0x80) --len;
        }
        memcpy(c->name, name, len);
        c->name[len] = 0;
        break;
    }
    if (c->source == XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE && xiaotai_json_view_get(&item, "online", &value))
        c->online_known = !xiaotai_json_view_bool(&value, &c->online);
    c->peer_video = peer_profile(item, c->source == XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT);
    return true;
}
