/* The F9D_D 1.7.0 and TiRTC ABI hashes are verified by the board build.
 * time64_now is TiRTC's UTC-millisecond clock. Its normal implementation
 * queries the filesystem-backed platform clock on every call. */
#include <stddef.h>

typedef struct {
    uint32_t calendar[2], seconds, milliseconds;
    int32_t timezone;
} video_native_utc_t;

_Static_assert(sizeof(video_native_utc_t)==20 && _Alignof(video_native_utc_t)==4 &&
               offsetof(video_native_utc_t,seconds)==8 &&
               offsetof(video_native_utc_t,milliseconds)==12, "F9 system UTC ABI");
extern int32_t appGetSystemTimeUtcSync(video_native_utc_t *value);
extern uint64_t __real_time64_now(void);

static struct {
    uint32_t generation, last_tick, checked_tick;
    uint64_t last_ms;
    bool anchored, disabled, busy;
} s_video_clock;

static uint32_t video_clock_generation_locked(void)
{
    return s_wanted && (s_owner==DEMO_TIRTC_OWNER_WECHAT || s_owner==DEMO_TIRTC_OWNER_DEV_CHAT)
        ? s_generation : 0U;
}

uint64_t __wrap_time64_now(void)
{
    liot_rtos_enter_critical();
    uint32_t generation=video_clock_generation_locked();
    if (generation!=s_video_clock.generation) {
        s_video_clock.generation=generation;
        s_video_clock.anchored=false;
        s_video_clock.disabled=false;
    }
    if (!generation || s_video_clock.busy || s_video_clock.disabled) {
        liot_rtos_exit_critical();
        return __real_time64_now();
    }
    s_video_clock.busy=true;
    const bool anchored=s_video_clock.anchored;
    const uint32_t previous_tick=s_video_clock.last_tick, checked=s_video_clock.checked_tick;
    const uint64_t previous_ms=s_video_clock.last_ms;
    liot_rtos_exit_critical();

    video_native_utc_t utc={0};
    const int ret=appGetSystemTimeUtcSync(&utc);
    const uint32_t tick=liot_rtos_get_running_time();
    const bool valid=!ret && utc.seconds>=1577836800U && utc.seconds<=4102444800U &&
                     utc.milliseconds<1000U;
    const uint64_t wall=(uint64_t)utc.seconds*1000U+utc.milliseconds;
    const int64_t drift=(int64_t)wall-(int64_t)previous_ms-(uint32_t)(tick-previous_tick);
    const bool stepped=anchored && (drift < -1500 || drift > 1500);
    const bool check=!valid || !anchored || stepped || tick-checked>=5000U;
    const uint64_t native=check ? __real_time64_now() : 0U;
    const bool delayed=check && liot_rtos_get_running_time()-tick>200U;
    /* Native UTC can have second resolution. Account for that precision and
     * for crossing a seconds boundary between the two sequential readings. */
    const uint64_t reference_sec=native/1000U;
    const bool disagree=check && valid && !delayed &&
        (reference_sec+1U<utc.seconds || reference_sec>(uint64_t)utc.seconds+1U);
    const bool trusted=valid && !delayed && !disagree;
    liot_rtos_enter_critical();
    const bool current=video_clock_generation_locked()==generation && s_video_clock.generation==generation;
    s_video_clock.busy=false;
    if (current) {
        s_video_clock.anchored=trusted;
        if (disagree) s_video_clock.disabled=true;
        if (trusted) {
            s_video_clock.last_ms=wall;
            s_video_clock.last_tick=tick;
            if (check) s_video_clock.checked_tick=tick;
        }
    }
    liot_rtos_exit_critical();
    if (!current) return __real_time64_now();
    return trusted ? wall : native;
}
