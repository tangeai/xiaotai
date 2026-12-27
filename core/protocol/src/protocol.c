// SPDX-License-Identifier: MIT
/* Compatibility for protocol.h consumers until its retirement. The desk
 * event ABI and the cloud frame have the same representation. */
#include "xiaotai/protocol.h"
#include "xiaotai/cloud_protocol.h"
#include <string.h>

_Static_assert(sizeof(xiaotai_protocol_frame_t) == sizeof(xiaotai_cloud_protocol_frame), "frame ABI");
#define CHECK_FIELD(member) \
    _Static_assert(offsetof(xiaotai_protocol_frame_t, member) == offsetof(xiaotai_cloud_protocol_frame, member), #member)
CHECK_FIELD(kind);
CHECK_FIELD(u.call.peer);
CHECK_FIELD(u.call.reason);
CHECK_FIELD(u.caption.emotion);
CHECK_FIELD(u.caption.text);
CHECK_FIELD(u.profile.firmware_version);
CHECK_FIELD(u.profile.build_number);
CHECK_FIELD(u.profile.has_build);

const char *xiaotai_protocol_kind_name(xiaotai_protocol_kind_t kind)
{
    return xiaotai_cloud_protocol_kind_name((xiaotai_cloud_protocol_kind)kind);
}

const char *xiaotai_protocol_emotion_name(xiaotai_protocol_emotion_t emotion)
{
    return xiaotai_cloud_protocol_emotion_name((xiaotai_cloud_protocol_emotion)emotion);
}

const char *xiaotai_protocol_emotion_word(xiaotai_protocol_emotion_t emotion)
{
    return xiaotai_cloud_protocol_emotion_word((xiaotai_cloud_protocol_emotion)emotion);
}

xiaotai_protocol_emotion_t xiaotai_protocol_emotion_find(const char *text)
{
    return (xiaotai_protocol_emotion_t)xiaotai_cloud_protocol_emotion_find(text);
}

xiaotai_err_t xiaotai_protocol_version(const char *version, char *core, size_t capacity, uint32_t *build)
{
    return xiaotai_cloud_protocol_version(version, core, capacity, build);
}

xiaotai_err_t xiaotai_protocol_profile_fill(xiaotai_protocol_frame_t *frame, const char *version, const char *chip,
                                            const char *board, const char *hw_rev, const char *family)
{
    if (!frame) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_cloud_protocol_frame cloud;
    xiaotai_err_t err = xiaotai_cloud_protocol_profile_fill(&cloud, version, chip, board, hw_rev, family);
    memcpy(frame, &cloud, sizeof cloud);
    return err;
}

xiaotai_err_t xiaotai_protocol_parse(const char *text, size_t length, xiaotai_protocol_frame_t *frame)
{
    if (!frame) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_cloud_protocol_frame cloud;
    xiaotai_err_t err = xiaotai_cloud_protocol_parse(text, length, &cloud);
    memcpy(frame, &cloud, sizeof cloud);
    return err;
}

xiaotai_err_t xiaotai_protocol_write(const xiaotai_protocol_frame_t *frame, char *out, size_t capacity,
                                     size_t *length)
{
    xiaotai_cloud_protocol_frame cloud;
    if (frame) memcpy(&cloud, frame, sizeof cloud);
    return xiaotai_cloud_protocol_write(frame ? &cloud : NULL, out, capacity, length);
}
