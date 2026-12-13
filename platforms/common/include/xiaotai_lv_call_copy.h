#pragma once
#include <stdbool.h>

static inline const char *xt_call_source(bool wechat, bool video)
{
    if (wechat) return video ? "微信视频" : "微信语音";
    return video ? "设备视频" : "设备语音";
}

static inline const char *xt_call_phase(bool incoming, bool connecting, bool ending)
{
    if (ending) return "正在结束…";
    if (incoming) return "来电";
    return connecting ? "正在连接…" : "通话中";
}

static inline const char *xt_call_status(bool incoming, bool connecting, bool ending, bool video)
{
    if (ending) return "正在结束通话…";
    if (incoming) return video ? "视频来电" : "语音来电";
    if (connecting) return "正在建立通话";
    return video ? "视频通话中" : "语音通话中";
}
