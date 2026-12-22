/* Single microphone-owner summaries. Never print from the ADC IRQ. */
#include "echo142_policy.h"
#include "xiaotai_capture142.h"
#ifndef XIAOTAI_ECHO_GATE_MODE
#define XIAOTAI_ECHO_GATE_MODE 1
#endif
static atomic_uint s_echo142_mode __attribute__((section(".sram_spinlock_section")));
static bool s_echo142_initialized;
static echo142_round_t s_echo142_round; /* s_ring_mutex */
static struct {
    pcm142_t raw,encoded;
    uint32_t held,resumes,accepted,negative,lock_busy,lost,due,seq,part;
    uint32_t view[40];bool was_held;
#ifdef XIAOTAI_203D1
    unsigned greeting_frames, greeting_open, status_skips, early_low, early_count;
#endif
} s_cap142;
static void capture142_init(void) {
    if(!s_echo142_initialized){atomic_init(&s_echo142_mode,XIAOTAI_ECHO_GATE_MODE);s_echo142_initialized=true;}
}
int xiaotai_audio_set_echo_gate_mode(unsigned mode) {
    if(mode!=1 && mode!=2)return BK_ERR_PARAM;
    capture142_init();atomic_store(&s_echo142_mode,mode);return BK_OK;
}
unsigned xiaotai_audio_echo_gate_mode(void) {
    capture142_init();return atomic_load(&s_echo142_mode);
}
#ifdef XIAOTAI_203D1
#ifndef XIAOTAI_AEC194
#error "203D1 requires ansA"
#endif
static atomic_uint first_dac203;
#endif
#ifdef XIAOTAI_GREETING207
#include "xiaotai_greeting207.h"
static greeting207_t greeting207;
static bool protect207(void)
{
    return !greeting207.reason && greeting207_enabled(
        s_codec == XIAOTAI_AUDIO_CODEC_OPUS_16K,
        s_uplink_codec == XIAOTAI_AUDIO_CODEC_ALAW_16K,
        atomic_load(&s_echo142_mode));
}
#endif
static bool capture142_held(void) {
    if(s_codec!=XIAOTAI_AUDIO_CODEC_OPUS_16K)return false;
    if(rtos_trylock_mutex(&s_ring_mutex)!=BK_OK){s_cap142.lock_busy++;return true;}
    bool busy=s_opus_count!=0 || atomic_load(&s_playback_in_progress);
    unsigned mode=atomic_load(&s_echo142_mode);
    bool prompt=atomic_load(&s_prompt_active);
    unsigned now=rtos_get_time();
#ifdef XIAOTAI_GREETING207
    if (greeting207_enabled(true,s_uplink_codec==XIAOTAI_AUDIO_CODEC_ALAW_16K,mode)) {
        bool hold = greeting207_hold(&greeting207,atomic_load(&first_dac203)!=0,
            s_echo142_round.ended,busy || prompt,now,atomic_load(&s_playback_tail_ms));
        if (!hold) {
            s_echo142_round.first=false;
            s_cap142.greeting_open=1;
        }
        rtos_unlock_mutex(&s_ring_mutex);
        return hold || prompt;
    }
#endif
    bool held=echo142_hold(&s_echo142_round,mode,prompt,busy,now,
        atomic_load(&s_playback_tail_ms));
#ifdef XIAOTAI_203D1
    /* 203D1 requires x194_open success for the AI Opus/16k A-law path.
     * Preserve prompt mute, privacy and the original mode-2 gate. */
    if(held && !prompt && s_echo142_round.first){
        unsigned stamp=atomic_load_explicit(&first_dac203,memory_order_acquire);
        held=greeting203_hold(mode,s_uplink_codec==XIAOTAI_AUDIO_CODEC_ALAW_16K,
                              held,stamp?rtos_get_time()-(stamp-1U):0);
        if(!held)s_cap142.greeting_open=1;
    }
#endif
    rtos_unlock_mutex(&s_ring_mutex);return held;
}
/* Both sides of read/DSP are checked. On reopening discard the current frame
 * plus unread ADC backlog, so no held-era frame is replayed as a fresh question. */
static bool capture142_allow(bool before) {
    bool after=capture142_held();
    if(before || after || s_cap142.was_held){
        s_cap142.held++;
        if(!after){byle_capture142_discard();s_cap142.resumes++;}
        s_cap142.was_held=after;return false;
    }
    return true;
}
static void capture142_poll(void) {
    uint32_t n=rtos_get_time();
    if((int32_t)(n-s_cap142.due)>=0){
        if(s_cap142.part<5)s_cap142.lost+=5-s_cap142.part;
        byle_capture142_t b;byle_capture142_snapshot(&b);
        uc143_emit(n,s_cap142.seq+1,b.produced,b.read_samples,
            s_pcm_rate_hz,
            s_cap142.raw.samples,s_cap142.encoded.samples,0);
        uint32_t v[]={n,b.produced,b.callbacks,b.first_ms,b.last_ms,b.overflow_events,b.overflow_samples,b.gate_flush_samples,
            b.read_samples,b.short_reads,b.short_samples,b.read_errors,b.ring_samples,b.requested_rate,b.handle_rate,b.hardware_gain,
            s_cap142.raw.samples,s_cap142.raw.peak,pcm142_rms(&s_cap142.raw),s_cap142.raw.near,
            s_cap142.encoded.samples,s_cap142.encoded.peak,pcm142_rms(&s_cap142.encoded),s_cap142.encoded.near,
            atomic_load(&s_echo142_mode),s_cap142.held,s_cap142.resumes,s_cap142.accepted,s_cap142.negative,s_cap142.lost,s_cap142.lock_busy,s_cap142.was_held,
            b.adc_con,b.adc_con1,b.aud_con,b.adda_con,b.pll_con,b.first_samples,b.gain,atomic_load(&s_playback_tail_ms)};
        memcpy(s_cap142.view,v,sizeof(v));s_cap142.seq++;s_cap142.part=0;s_cap142.due=n+2000;
        s_cap142.raw=(pcm142_t){0};s_cap142.encoded=(pcm142_t){0};
    }
    if(s_cap142.part<5){
        unsigned *v=s_cap142.view+8*s_cap142.part;
        const char *fmt=s_cap142.part==4 ? "XC142 g=%u p=%u v=%x,%x,%x,%x,%x,%u,%u,%u\n" : "XC142 g=%u p=%u v=%u,%u,%u,%u,%u,%u,%u,%u\n";
        if(!xiaotai_log_try_write(2,"CAP",fmt,s_cap142.seq,s_cap142.part,v[0],v[1],v[2],v[3],v[4],v[5],v[6],v[7]))s_cap142.lost++;
        s_cap142.part++;
    }
}
