// SPDX-License-Identifier: MIT
/* Transport only. The caller retains the frame and controls its timing. */
#include "terminal_conn.h"
#include "tirtc/tiRTC.h"

/* The frame and payload have distinct lifetimes. Only the small descriptor is
 * converted. The payload and the active generation stay pinned for the call. */
static TIRTCFRAMEINFO packet(const xt_rtc_frame_t *frame)
{
    return (TIRTCFRAMEINFO){
        .stream_id = frame->stream_id, .media = frame->media, .flags = frame->flags,
        .reserved = frame->reserved, .ts = frame->ts, .length = frame->length,
    };
}

int demo_tirtc_send_command(demo_tirtc_owner_e owner,
                            uint32_t session_generation,
                            uint32_t command,
                            const void *data,
                            uint32_t length)
{
    xt_rtc_link_t hconn = xt_conn_acquire(owner, session_generation);
    int ret;

    if (hconn == NULL)
    {
        return TIRTC_E_INVALID_HANDLE;
    }
    ret = TiRtcSendCommand(hconn, command, data, length);
    xt_conn_release(hconn);
    return ret;
}

int demo_tirtc_send_audio(demo_tirtc_owner_e owner,
                          uint32_t session_generation,
                          const xt_rtc_frame_t *frame,
                          const void *data)
{
    xt_rtc_link_t hconn;
    int ret;

    if (frame == NULL || data == NULL)
    {
        return TIRTC_E_INVALID_PARAMETER;
    }
    hconn = xt_conn_acquire(owner, session_generation);
    if (hconn == NULL)
    {
        return TIRTC_E_INVALID_HANDLE;
    }
    const TIRTCFRAMEINFO descriptor = packet(frame);
    ret = TiRtcSendAudioStream(hconn, &descriptor, data);
    xt_conn_release(hconn);
    return ret;
}

int demo_tirtc_subscribe_audio(demo_tirtc_owner_e owner,
                               uint32_t session_generation,
                               uint8_t stream_id)
{
    xt_rtc_link_t hconn = xt_conn_acquire(owner, session_generation);
    int ret;

    if (hconn == NULL)
    {
        return TIRTC_E_INVALID_HANDLE;
    }
    ret = TiRtcSubscribeAudio(hconn, stream_id);
    xt_conn_release(hconn);
    return ret;
}

int demo_tirtc_get_send_buffer_used(demo_tirtc_owner_e owner,
                                    uint32_t session_generation,
                                    size_t *used_bytes)
{
    xt_rtc_link_t hconn;

    if (used_bytes == NULL)
    {
        return TIRTC_E_INVALID_PARAMETER;
    }
    *used_bytes = 0U;
    hconn = xt_conn_acquire(owner, session_generation);
    if (hconn == NULL)
    {
        return TIRTC_E_INVALID_HANDLE;
    }
    *used_bytes = TiRtcGetSendBufferUsed(hconn);
    xt_conn_release(hconn);
    return 0;
}

#if XIAOTAI_ENABLE_VIDEO_CALL || XIAOTAI_ENABLE_LIVE_VIEW
int demo_tirtc_send_video(demo_tirtc_owner_e owner,
                         uint32_t session_generation,
                         const xt_rtc_frame_t *frame, const void *data)
{
    xt_rtc_link_t hconn;
    int ret;
    if (frame == NULL || data == NULL || frame->length == 0U)
        return TIRTC_E_INVALID_PARAMETER;
    hconn = xt_conn_acquire_video(owner, session_generation);
    if (hconn == NULL) return TIRTC_E_INVALID_HANDLE;
    const TIRTCFRAMEINFO descriptor = packet(frame);
    ret = TiRtcSendVideoStream(hconn, &descriptor, data);
    xt_conn_release(hconn);
    return ret;
}

int demo_tirtc_subscribe_video(demo_tirtc_owner_e owner,
                              uint32_t session_generation, uint8_t stream_id)
{
    xt_rtc_link_t hconn = xt_conn_acquire_video(owner, session_generation);
    int ret;
    if (hconn == NULL) return TIRTC_E_INVALID_HANDLE;
    ret = TiRtcSubscribeVideo(hconn, stream_id);
    xt_conn_release(hconn);
    return ret;
}

int demo_tirtc_unsubscribe_video(demo_tirtc_owner_e owner,
                                uint32_t session_generation, uint8_t stream_id)
{
    xt_rtc_link_t hconn = xt_conn_acquire_video(owner, session_generation);
    int ret;
    if (hconn == NULL) return TIRTC_E_INVALID_HANDLE;
    ret = TiRtcUnsubscribeVideo(hconn, stream_id);
    xt_conn_release(hconn);
    return ret;
}
#endif
