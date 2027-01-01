// SPDX-License-Identifier: MIT
#pragma once
#include "cloud_internal.h"
#include "cloud_peer_video.h"
#include "cloud_utf8.h"
#include "xiaotai/json.h"

/* Reject duplicate routing fields as well as malformed or truncated strings. */
static inline int member(const xiaotai_json_doc_t *doc, int obj, const char *key)
{
    int found = -1;
    for (size_t i = 1; i < doc->count; i++)
        if (doc->tokens[i].parent == obj && xiaotai_json_equals(doc, (int)i, key)) {
            if (found >= 0)
                return -2;
            found = (int)i + 1;
        }
    return found;
}

static inline bool signal_field(const xiaotai_json_doc_t *doc, int obj, const char *key, char *out, size_t cap)
{
    int i = member(doc, obj, key);
    return i == -1 || (i >= 0 && !xiaotai_json_string(doc, i, out, cap, NULL) && cloud_utf8(out));
}

#define CLOUD(name) XIAOTAI_CLOUD_SERVICE_##name
#if CLOUD_CONTACTS
static inline void optional_field(const xiaotai_json_doc_t *doc, int obj, const char *key, char *out, size_t cap)
{
    if (!signal_field(doc, obj, key, out, cap)) *out = 0;
}
#endif

#if CLOUD_CONTACTS
uint8_t cloud_notice_video(const xiaotai_json_doc_t *doc, int obj, bool video, xiaotai_cloud_service_peer_video *peer,
                           xiaotai_cloud_service_voip_signal *wx, const Signals *state);
#endif
#if XIAOTAI_FEATURE_WECHAT
bool cloud_request_wx_call_id(const xiaotai_json_doc_t *doc, int obj, char *call, size_t cap);
xiaotai_err_t cloud_notice_wechat(Session *s, const xiaotai_json_doc_t *doc, int obj, unsigned kind,
                                  const char *data, size_t size);
#endif
