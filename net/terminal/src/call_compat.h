// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/terminal/call_intent.h"
#include "xiaotai_terminal_config.h"

/* Preserve the two existing caller signatures. The assembled product owns
 * the default media type, including a voice-only build's rejection of video. */
static inline const char *ai_call_parse(const cJSON *root, ai_call_request_t *request)
{
    return xt_call_parse(root, XIAOTAI_ENABLE_VIDEO_CALL, request);
}

#if XIAOTAI_ENABLE_VIDEO_CALL
static inline char *ai_call_reply_json(const char *id, bool ok, const char *status,
                                       const char *message, bool wechat, bool video,
                                       bool numeric_id)
{
    return xt_call_reply(id, ok, status, message, wechat, video, numeric_id);
}
#else
static inline char *ai_call_reply_json(const char *id, bool ok, const char *status,
                                       const char *message, bool wechat, bool numeric_id)
{
    return xt_call_reply(id, ok, status, message, wechat, false, numeric_id);
}
#endif
