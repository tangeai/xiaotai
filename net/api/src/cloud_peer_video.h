// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/cloud_service.h"
#include "xiaotai/json_view.h"
#include <string.h>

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
    if (value.type != XIAOTAI_JSON_STRING || value.length == 2) return PEER_CODEC(UNKNOWN);
    char name[sizeof "mjpeg"];
    /* Longer names cannot match. Decode JSON escapes before folding ASCII. */
    if (xiaotai_json_view_string(&value, name, sizeof name, NULL)) return PEER_CODEC(NONE);
    for (char *p = name; *p; ++p)
        if (*p >= 'A' && *p <= 'Z') *p += 'a' - 'A';
    if (!strcmp(name, "h265")) return PEER_CODEC(H265);
    if (!strcmp(name, "h264")) return PEER_CODEC(H264);
    if (!strcmp(name, "mjpeg") || !strcmp(name, "jpeg")) return PEER_CODEC(MJPEG);
    return PEER_CODEC(NONE);
}

static inline uint8_t peer_codecs(xiaotai_json_view_t field, bool wechat)
{
    if (wechat) {
        const uint8_t codec = peer_encoding(field);
        return codec == PEER_CODEC(H265) ? PEER_CODEC(NONE) : codec;
    }
    if (field.type != XIAOTAI_JSON_ARRAY) return PEER_CODEC(UNKNOWN);
    xiaotai_json_view_iter_t iter;
    xiaotai_json_view_t value;
    xiaotai_json_view_iter(&field, &iter);
    uint8_t first = PEER_CODEC(NONE), bits = 0;
    while (xiaotai_json_view_next(&iter, NULL, &value)) {
        const uint8_t codec = peer_encoding(value);
        if (codec == PEER_CODEC(UNKNOWN)) return PEER_CODEC(UNKNOWN);
        if (codec == PEER_CODEC(NONE)) continue;
        if (!bits) first = codec;
        bits |= xiaotai_cloud_service_video_bits(codec);
    }
    if (!(bits & (bits - 1U))) return first;
    if (bits & XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_H265) return XIAOTAI_CLOUD_SERVICE_VIDEO_SET(bits);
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

static inline bool sends_video(uint8_t dir)
{
    return dir == XIAOTAI_CLOUD_SERVICE_VOIP_SENDONLY || dir == XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV;
}

static inline bool receives_video(uint8_t dir)
{
    return dir == XIAOTAI_CLOUD_SERVICE_VOIP_RECVONLY || dir == XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV;
}

/* Presence, not successful decoding, excludes a gateway offer. Even an empty,
 * malformed or duplicate profile must not silently turn the camera on. */
static inline bool peer_offer_absent(xiaotai_json_view_t item)
{
    xiaotai_json_view_t field;
    return item.type == XIAOTAI_JSON_OBJECT && !xiaotai_json_view_get(&item, "profiles", &field) &&
           !xiaotai_json_view_get(&item, "up_video_mt", &field) &&
           !xiaotai_json_view_get(&item, "down_video_mt", &field);
}

static inline bool camera_allowed(xiaotai_json_view_t item, const char *key)
{
    xiaotai_json_view_t field;
    if (!xiaotai_json_view_get(&item, key, &field)) return true;
    field = peer_field(item, key);
    int64_t status;
    return !xiaotai_json_view_int(&field, &status) && status == 0;
}
