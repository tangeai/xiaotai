/* One frame remains on the playback stack until accepted or explicitly failed.
 * No new queue/allocation. Never silently decode the next packet over its tail. */
#include "../include/xiaotai_audio_blackbox.h"
#if XIAOTAI_AUDIO_BLACKBOX
static int playback_bb_depth(void)
{
    /* Observation cannot add a blocking wait to the playback path. */
    if(rtos_trylock_mutex(&s_ring_mutex)!=BK_OK)return -1;
    int depth=s_codec==XIAOTAI_AUDIO_CODEC_OPUS_16K?(int)s_opus_count:
        (int)(s_ring_count/AUDIO_ALAW_FRAME_BYTES);
    rtos_unlock_mutex(&s_ring_mutex);return depth;
}
#endif
#define PCM_FRAME_DEADLINE_MS 120U
static void playback_commit_prefix(size_t samples,
                                   bool media, uint32_t *fraction)
{
    if (!samples || !media) return;
    uint32_t now=rtos_get_time();
    uint32_t rate=s_pcm_rate_hz;
    uint32_t scaled=(uint32_t)samples*1000U+*fraction;
    uint32_t duration=scaled/rate; *fraction=scaled%rate;
    xbb_written(now,duration);
    atomic_store(&s_last_downlink_ms,now);
    atomic_fetch_add(&s_playback_pcm_ms,duration);
    uint32_t tail=atomic_load(&s_playback_tail_ms);
    atomic_store(&s_playback_tail_ms,xiaotai_audio_playback_tail_after_write(tail,now,duration));
    if (s_codec==XIAOTAI_AUDIO_CODEC_OPUS_16K) {
        rtos_lock_mutex(&s_ring_mutex);
        xiaotai_audio_buffer_written(&s_ai_buffer,duration,now);
        byle_playout_after_write(&s_ai_buffer);
        rtos_unlock_mutex(&s_ring_mutex);
    }
}

static int playback_write_frame(const int16_t *pcm, size_t samples,
    bool media, uint32_t *fraction, size_t *written, unsigned *partial, unsigned *zero)
{
    uint32_t start=rtos_get_time();
    const size_t wanted=samples*sizeof(*pcm); *written=0;
    while (*written<wanted && s_play_run) {
        size_t accepted=0,remaining=wanted-*written;
        xbb_queue(playback_bb_depth(),(unsigned)remaining);
        const int16_t *prefix=pcm+*written/sizeof(*pcm);
        int rc=s_board_audio->write_pcm(s_board_audio->context,prefix,
                                        remaining/sizeof(*pcm),&accepted);
        if (accepted>remaining || accepted%sizeof(*pcm)) return BK_ERR_PARAM;
        if (accepted) {
            playback_commit_prefix(accepted/sizeof(*pcm),media,fraction);
            *written+=accepted;
            if (accepted<remaining) ++*partial;
        } else ++*zero;
        if (rc!=BK_OK) return rc;
        if (*written==wanted) return BK_OK;
        if ((uint32_t)(rtos_get_time()-start)>=PCM_FRAME_DEADLINE_MS) return BK_FAIL;
        xbb_sleep_before(rtos_get_time(),playback_bb_depth(),(unsigned)(wanted-*written));
        rtos_delay_milliseconds(1U);
        xbb_sleep_after(rtos_get_time(),playback_bb_depth(),(unsigned)(wanted-*written));
    }
    return BK_ERR_NOT_INIT;
}
