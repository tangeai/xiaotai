/* Video is not available on the ACE86S baseboard (no camera/CSI).
 * Provide the platform API so the audio-only product links and reports the
 * capability as unsupported. */
#include "xiaotai_video.h"

#include "byle_compat.h"

int xiaotai_video_init(void)
{
    return BK_OK;
}

int xiaotai_video_start(xiaotai_video_uplink_fn uplink, void *context)
{
    (void)uplink;
    (void)context;
    return BK_ERR_NOT_SUPPORT;
}

int xiaotai_video_request_keyframe(void)
{
    return BK_ERR_NOT_SUPPORT;
}

int xiaotai_video_stop(void)
{
    return BK_OK;
}

bool xiaotai_video_running(void)
{
    return false;
}
