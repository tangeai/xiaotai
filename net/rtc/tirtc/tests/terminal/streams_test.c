// SPDX-License-Identifier: MIT
#include "terminal_conn.h"
#include "tirtc/tiRTC.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>

enum { STALE = 6, ACTIVE = 7, SDK_BUSY = -37 };
static int refs, calls;
static unsigned char data[4];
static xt_rtc_frame_t frame = {3, XT_RTC_OPUS, 1, 0, 0x12345678, sizeof(data)};
static tirtc_conn_t const link = (tirtc_conn_t)(void *)&refs;

xt_rtc_link_t xt_conn_acquire(demo_tirtc_owner_e who, uint32_t generation)
{
    if (who != CALL || generation != ACTIVE) return NULL;
    assert(!refs);
    ++refs;
    return &refs;
}
void xt_conn_release(xt_rtc_link_t h)
{
    assert(h == link && refs == 1);
    --refs;
}
static int send(tirtc_conn_t h, const TIRTCFRAMEINFO *f, const void *bytes)
{
    assert(h == link && refs == 1 && bytes == data);
    assert(f && f->stream_id == frame.stream_id && f->media == frame.media && f->flags == frame.flags);
    assert(f->reserved == frame.reserved && f->ts == frame.ts && f->length == frame.length);
    ++calls;
    return SDK_BUSY;
}
int TiRtcSendCommand(tirtc_conn_t h, uint32_t id, const void *p, uint32_t n)
{
    assert(id == 42 && n == sizeof(data));
    assert(h == link && refs == 1 && p == data);
    ++calls;
    return SDK_BUSY;
}
int TiRtcSendAudioStream(tirtc_conn_t h, const TIRTCFRAMEINFO *f, const void *p)
{
    return send(h, f, p);
}
int TiRtcSubscribeAudio(tirtc_conn_t h, uint8_t id)
{
    assert(h == link && refs == 1 && id == 11);
    return SDK_BUSY;
}
size_t TiRtcGetSendBufferUsed(tirtc_conn_t h)
{
    assert(h == link && refs == 1);
    return 345;
}
#if XT_TEST_VIDEO
xt_rtc_link_t xt_conn_acquire_video(demo_tirtc_owner_e who, uint32_t generation)
{
    return who == VIEW ? xt_conn_acquire(CALL, generation) : NULL;
}
int TiRtcSendVideoStream(tirtc_conn_t h, const TIRTCFRAMEINFO *f, const void *p)
{
    return send(h, f, p);
}
int TiRtcSubscribeVideo(tirtc_conn_t h, uint8_t id)
{
    assert(h == link && refs == 1 && id == 22);
    return 0;
}
int TiRtcUnsubscribeVideo(tirtc_conn_t h, uint8_t id)
{
    assert(h == link && refs == 1 && id == 22);
    return SDK_BUSY;
}
#endif

int main(void)
{
    size_t bytes = 99;
    assert(demo_tirtc_send_audio(CALL, ACTIVE, NULL, data) == TIRTC_E_INVALID_PARAMETER);
    assert(demo_tirtc_send_audio(CALL, STALE, &frame, data) == TIRTC_E_INVALID_HANDLE);
    assert(demo_tirtc_get_send_buffer_used(CALL, ACTIVE, NULL) == TIRTC_E_INVALID_PARAMETER);
    assert(demo_tirtc_get_send_buffer_used(CALL, STALE, &bytes) == TIRTC_E_INVALID_HANDLE && !bytes);
    assert(!refs && !calls);
    assert(!demo_tirtc_get_send_buffer_used(CALL, ACTIVE, &bytes) && bytes == 345);
    assert(demo_tirtc_send_command(CALL, ACTIVE, 42, data, sizeof(data)) == SDK_BUSY);
    assert(demo_tirtc_send_audio(CALL, ACTIVE, &frame, data) == SDK_BUSY);
    assert(demo_tirtc_subscribe_audio(CALL, ACTIVE, 11) == SDK_BUSY);
    assert(!refs && calls == 2);
#if XT_TEST_VIDEO
    frame.media = XT_RTC_JPEG;
    xt_rtc_frame_t empty = {0};
    assert(demo_tirtc_send_video(VIEW, ACTIVE, &empty, data) == TIRTC_E_INVALID_PARAMETER);
    assert(demo_tirtc_send_video(CALL, ACTIVE, &frame, data) == TIRTC_E_INVALID_HANDLE);
    assert(demo_tirtc_send_video(VIEW, ACTIVE, &frame, data) == SDK_BUSY);
    assert(!demo_tirtc_subscribe_video(VIEW, ACTIVE, 22));
    assert(demo_tirtc_unsubscribe_video(VIEW, ACTIVE, 22) == SDK_BUSY);
    assert(!refs && calls == 3);
#endif
    return 0;
}
