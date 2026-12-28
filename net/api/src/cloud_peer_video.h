// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/cloud_service.h"
#include "xiaotai/json_view.h"

/* Ambiguous fields cannot authorize a direction, even when the first value is valid. */
static inline xiaotai_json_view_t peer_field(xiaotai_json_view_t object, const char *name)
{
    xiaotai_json_view_iter_t iter;
    xiaotai_json_view_t key, value, found = {.type = 0};
    xiaotai_json_view_iter(&object, &iter);
    while (xiaotai_json_view_next(&iter, &key, &value)) {
        if (!xiaotai_json_view_equals(&key, name)) continue;
        if (found.type) return (xiaotai_json_view_t){.type = 0};
        found = value;
    }
    return found;
}

#define PEER_CODEC(name) XIAOTAI_CLOUD_SERVICE_CODEC_##name
static inline uint8_t peer_encoding(xiaotai_json_view_t value)
{
    if (xiaotai_json_view_equals(&value, "h264")) return PEER_CODEC(H264);
    if (xiaotai_json_view_equals(&value, "mjpeg")) return PEER_CODEC(MJPEG);
    return PEER_CODEC(UNKNOWN);
}

/* Mirror scene() on the profile writer. A partially understood list is not a valid offer. */
static inline uint8_t peer_codecs(xiaotai_json_view_t field, bool wechat)
{
    if (wechat)
        return xiaotai_json_view_equals(&field, "none") ? PEER_CODEC(NONE) : peer_encoding(field);
    if (field.type != XIAOTAI_JSON_ARRAY) return PEER_CODEC(UNKNOWN);
    xiaotai_json_view_iter_t iter;
    xiaotai_json_view_t value;
    xiaotai_json_view_iter(&field, &iter);
    if (!xiaotai_json_view_next(&iter, NULL, &value)) return PEER_CODEC(NONE);
    uint8_t first = peer_encoding(value);
    if (!first || !xiaotai_json_view_next(&iter, NULL, &value)) return first;
    uint8_t second = peer_encoding(value);
    if (!second || first == second || xiaotai_json_view_next(&iter, NULL, &value))
        return PEER_CODEC(UNKNOWN);
    return first == PEER_CODEC(H264) ? PEER_CODEC(H264_THEN_MJPEG) : PEER_CODEC(MJPEG_THEN_H264);
}
#undef PEER_CODEC

static inline xiaotai_cloud_service_peer_video peer_profile(xiaotai_json_view_t item, bool wechat)
{
    xiaotai_json_view_t profiles;
    if (xiaotai_json_view_get(&item, "profiles", &profiles))
        item = peer_field(peer_field(item, "profiles"), wechat ? "voip" : "call");
    return (xiaotai_cloud_service_peer_video){
        .up_video = peer_codecs(peer_field(item, "up_video_mt"), wechat),
        .down_video = peer_codecs(peer_field(item, "down_video_mt"), wechat)};
}
