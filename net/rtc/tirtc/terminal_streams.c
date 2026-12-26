// SPDX-License-Identifier: MIT
/* Transport only. The caller retains the frame and controls its timing. */
#include "terminal_conn.h"

int demo_tirtc_send_command(demo_tirtc_owner_e owner,
                            uint32_t session_generation,
                            uint32_t command,
                            const void *data,
                            uint32_t length)
{
    tirtc_conn_t hconn = xt_conn_acquire(owner, session_generation);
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
                          const TIRTCFRAMEINFO *frame,
                          const void *data)
{
    tirtc_conn_t hconn;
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
    ret = TiRtcSendAudioStream(hconn, frame, data);
    xt_conn_release(hconn);
    return ret;
}

int demo_tirtc_subscribe_audio(demo_tirtc_owner_e owner,
                               uint32_t session_generation,
                               uint8_t stream_id)
{
    tirtc_conn_t hconn = xt_conn_acquire(owner, session_generation);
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
    tirtc_conn_t hconn;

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
                         const TIRTCFRAMEINFO *frame, const void *data)
{
    tirtc_conn_t hconn;
    int ret;
    if (frame == NULL || data == NULL || frame->length == 0U)
        return TIRTC_E_INVALID_PARAMETER;
    hconn = xt_conn_acquire_video(owner, session_generation);
    if (hconn == NULL) return TIRTC_E_INVALID_HANDLE;
    ret = TiRtcSendVideoStream(hconn, frame, data);
    xt_conn_release(hconn);
    return ret;
}

int demo_tirtc_subscribe_video(demo_tirtc_owner_e owner,
                              uint32_t session_generation, uint8_t stream_id)
{
    tirtc_conn_t hconn = xt_conn_acquire_video(owner, session_generation);
    int ret;
    if (hconn == NULL) return TIRTC_E_INVALID_HANDLE;
    ret = TiRtcSubscribeVideo(hconn, stream_id);
    xt_conn_release(hconn);
    return ret;
}

int demo_tirtc_unsubscribe_video(demo_tirtc_owner_e owner,
                                uint32_t session_generation, uint8_t stream_id)
{
    tirtc_conn_t hconn = xt_conn_acquire_video(owner, session_generation);
    int ret;
    if (hconn == NULL) return TIRTC_E_INVALID_HANDLE;
    ret = TiRtcUnsubscribeVideo(hconn, stream_id);
    xt_conn_release(hconn);
    return ret;
}
#endif
