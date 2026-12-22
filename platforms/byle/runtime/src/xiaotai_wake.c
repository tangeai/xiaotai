/* Wake bridge on the ACE86S: reuse the Byle KWS engine as the wake sensor.
 *
 * KWS posts intent only. Audio start and stop own the ADC handoff. */
#include "xiaotai_wake.h"
#include "xiaotai_handoff202.h"
#include "xiaotai_audio_blackbox.h"

#include "byle_compat.h"
#include "byle_osal.h"
#include "xiaotai_app.h"
#include "xiaotai_audio_arbiter.h"
#include "xiaotai_log.h"
#include "xiaotai_mem_diag.h"

#include <stdatomic.h>
#if defined(XIAOTAI_204D1) && defined(XIAOTAI_203D1)
#include <stdio.h>
#include "xiaotai_net_prompt.h"

/* One writer per aligned field, read-only snapshots by the control task.
 * Do not log, allocate, acquire locks or reset counters in the ADC callback. */
volatile struct kws209_counts xiaotai_kws_counts;
static atomic_bool s_bound209;

void xiaotai_wake_bound(void)
{
    atomic_store(&s_bound209, true);
}
#endif

#include "byle_kws_app.h"
#include "byle_kws_lib.h"
#include "byle_mic_ssp.h"
#include "byle_msg.h"
#include "os/os_api.h"

#define TAG "xiaotai_wake"

/* Build 40 measured the vendor wake-up path at 131584 bytes of BR28 physical
 * pages: ansA_open ssp_size=118744, kws_audio_alloc_use_cbuff=8192 and the
 * byle_ans task stack of 2044 bytes. Reopening it synchronously inside the
 * board stop left 39 pages (4992 bytes) against the 7552-byte control-task
 * stack remap, so the SDK asserted in vmalloc_v2. Wait for the close path to
 * settle, then restore only when the pool also covers the switch that follows. */
#define KWS_RESTORE_DEMAND_BYTES 131584U
#define KWS_RESTORE_SWITCH_GUARD_BYTES (16U * 1024U)
#define KWS_RESTORE_MIN_PHYSICAL_BYTES \
    (KWS_RESTORE_DEMAND_BYTES + KWS_RESTORE_SWITCH_GUARD_BYTES)
#define KWS_RESTORE_SETTLE_MS 500U
#define KWS_RESTORE_DEADLINE_MS 10000U

static atomic_bool s_started;
static atomic_flag s_kws_access = ATOMIC_FLAG_INIT;
static bool s_mic_released; /* Accessed under the board audio lifecycle lock. */
static struct {
    bool armed;
    uint32_t ready_ms;
    uint32_t deadline_ms;
} s_restore;
/* Guards the restore bookkeeping above. Never held across an SDK call. */
static atomic_flag s_restore_lock = ATOMIC_FLAG_INIT;
static atomic_bool s_restore_running;

static bool restore_lock(void)
{
    return !atomic_flag_test_and_set(&s_restore_lock);
}

static void restore_unlock(void)
{
    atomic_flag_clear(&s_restore_lock);
}

static int kws_event_handler(int cmd_index, char *command)
{
    if (!atomic_load(&s_started)) return -1;
    if (cmd_index != eCMD_wakeup_uni) return -1;
    BK_LOGI(TAG, "wake index=%d command=%s\n", cmd_index,
            command == NULL ? "" : command);
    X195D("hit");
    if(xiaotai_app_request_ai_start()!=0){X195D("queue_err");}
    return -1; /* stop handler chain */
}

int xiaotai_wake_run_kws(int (*run)(void))
{
    if (atomic_flag_test_and_set(&s_kws_access)) return -1;
    /* The recognizer loop running is the definitive proof that KWS owns the
     * microphone, including when the engine came up after wake_start(). */
    if (xiaotai_audio_arbiter_adc_owner() != XIAOTAI_AUDIO_OWNER_KWS) {
        xiaotai_audio_arbiter_note_adc_acquire(XIAOTAI_AUDIO_OWNER_KWS,
                                               "asr-loop");
    }
    int rc = run();
    atomic_flag_clear(&s_kws_access);
    return rc;
}

static bool wait_for_restore_idle(void)
{
    unsigned waits = 0;
    while (atomic_load(&s_restore_running) && waits++ < 50U) os_time_dly(1);
    return !atomic_load(&s_restore_running);
}

int xiaotai_wake_release_mic(void)
{
    /* A session can start from the button or the console while the restore is
     * still armed. Keep the microphone and drop the pending wake-up. */
    xiaotai_wake_cancel_restore();
    if (!wait_for_restore_idle()) {
        BK_LOGW(TAG, "KWS microphone handoff blocked by an in-flight restore\n");
        return -1;
    }
    if (s_mic_released) {
#ifdef XIAOTAI_203D1
        X202("kws_reuse",0,0);
#endif
        return 0;
    }
    unsigned waits = 0;
    while (atomic_flag_test_and_set(&s_kws_access)) {
        if (waits++ >= 20U) {
            BK_LOGW(TAG, "KWS microphone handoff timed out waiting for ASR\n");
            return -1;
        }
        os_time_dly(1);
    }
    if (!byle_kws_is_running()) {
        BK_LOGW(TAG, "KWS microphone handoff blocked running=0 mic_open=%d\n",
                is_byle_mic_open());
        atomic_flag_clear(&s_kws_access);
        return -1;
    }
    /* The SDK sleep command synchronously releases ADC, audio buffers and
     * the KWS clock, keeping the recognizer and its task available. */
#if XIAOTAI_MEM_DIAG
    xiaotai_mem_component("kws_deinit", 0, -1, -2, -2);
#endif
#if XIAOTAI_KWS_RELEASE_TUNE
    /* Full teardown instead: the recognizer workspace (30 KiB decoder pool)
     * is only freed on exit. ansA (the AEC) stays open so the wake-up rebuild
     * is cheap; the byle_asr task is recreated on restore. */
    int rc = byle_kws_app_exit_keep_ans();
#else
    int rc = byle_kws_app_msg(MSG_BYLE_KWS_SLEEP, 0);
#endif
    bool running = byle_kws_is_running();
    bool mic_open = is_byle_mic_open();
#if XIAOTAI_MEM_DIAG
    xiaotai_mem_component("kws_deinit", 1, rc, -2, -2);
#endif
    s_mic_released = !running;
    if (!s_mic_released) atomic_flag_clear(&s_kws_access);
    BK_LOGI(TAG, "KWS microphone handoff sdk_rc=%d running=%d mic_open=%d\n",
            rc, running, mic_open);
    if (rc == 0 && !running && !mic_open) {
        xiaotai_audio_arbiter_note_adc_release(XIAOTAI_AUDIO_OWNER_KWS,
                                          "mic-handoff");
        return 0;
    }
    return -1;
}

void xiaotai_wake_cancel_restore(void)
{
    if (!restore_lock()) return;
    s_restore.armed = false;
    restore_unlock();
}

void xiaotai_wake_restore_mic(void)
{
    if (!restore_lock()) return;
    if (!s_mic_released || s_restore.armed) {
        restore_unlock();
        return;
    }
    uint32_t now_ms = rtos_get_time();
    s_restore.armed = true;
    s_restore.ready_ms = now_ms + KWS_RESTORE_SETTLE_MS;
    s_restore.deadline_ms = now_ms + KWS_RESTORE_DEADLINE_MS;
    restore_unlock();
    /* The KWS access flag is still held from the handoff, so the ASR loop
     * cannot reopen the recognizer while the restore is pending. */
    BK_LOGI(TAG, "KWS restore armed free=%u floor=%u\n",
            (unsigned)byle_get_free_physical_bytes(),
            (unsigned)KWS_RESTORE_MIN_PHYSICAL_BYTES);
}

static void kws_restore_now(uint32_t free_bytes)
{
#if XIAOTAI_MEM_DIAG
    xiaotai_mem_component("kws_restart", 0, -1, -2, -2);
#endif
#if XIAOTAI_KWS_RELEASE_TUNE
    /* Rebuild the recognizer (recreate the task, re-open the microphone and
     * re-allocate the decoder pool); ansA was kept alive across the session.
     * byle_kws_app() returns before the fresh recognizer task flips the
     * running state, so wait for it (bounded, ~200 ms). */
    int rc = byle_kws_app_msg(MSG_BYLE_KWS_START, 0);
    unsigned start_waits = 0;
    while (!byle_kws_is_running() && start_waits++ < 20U) os_time_dly(1);
#else
    int rc = byle_kws_app_msg(MSG_BYLE_KWS_WAKEUP, 0);
#endif
    bool running = byle_kws_is_running();
    bool mic_open = is_byle_mic_open();
#if XIAOTAI_MEM_DIAG
    xiaotai_mem_component("kws_restart", 1, rc, -2, -2);
#endif
    BK_LOGI(TAG,
            "KWS microphone restore sdk_rc=%d running=%d mic_open=%d mode=%d free=%u\n",
            rc, running, mic_open, byle_kws_mode_get(), (unsigned)free_bytes);
    atomic_flag_clear(&s_kws_access);
    if (rc != 0 || !running || !mic_open) {
        /* The engine is half-initialized, so the device can no longer be woken
         * by voice. Recover instead of staying deaf. */
        BK_LOGE(TAG, "KWS restore incomplete; rebooting\n");
        rtos_delay_milliseconds(200);
        bk_reboot();
    }
    xiaotai_audio_arbiter_note_adc_acquire(XIAOTAI_AUDIO_OWNER_KWS, "mic-restore");
}

void xiaotai_wake_service_restore(uint32_t now_ms)
{
    if (!restore_lock()) return;
    if (!s_restore.armed || (int32_t)(now_ms - s_restore.ready_ms) < 0) {
        restore_unlock();
        return;
    }
    uint32_t free_bytes = byle_get_free_physical_bytes();
#ifdef XIAOTAI_203D1
    /* A long ringing call can outlive the old deadline. Never reboot
     * solely because we intentionally postponed this restore. */
    if (free_bytes < KWS_RESTORE_MIN_PHYSICAL_BYTES) {
        bool report=(int32_t)(now_ms-s_restore.deadline_ms)>=0;
        if (report) s_restore.deadline_ms=now_ms+KWS_RESTORE_DEADLINE_MS;
        s_restore.ready_ms=now_ms+250U;
        restore_unlock();
        if(report)X202("kws_low",0,free_bytes);
        return;
    }
#else
    if (free_bytes < KWS_RESTORE_MIN_PHYSICAL_BYTES &&
        (int32_t)(now_ms - s_restore.deadline_ms) < 0) {
        restore_unlock();
        return;
    }
#endif
    /* Claim the restore so a concurrent session start cannot reuse the
     * microphone while the vendor engine is reopening it. */
    s_restore.armed = false;
    s_mic_released = false;
    atomic_store(&s_restore_running, true);
    restore_unlock();

#ifdef XIAOTAI_203D1
    X202("kws_start",0,free_bytes);
#else
    if (free_bytes < KWS_RESTORE_MIN_PHYSICAL_BYTES) {
        /* Never start an allocation the page pool cannot finish: the SDK asserts
         * in vmalloc_v2 and loses the diagnostics collected so far. */
        BK_LOGE(TAG, "KWS restore starved free=%u floor=%u; rebooting\n",
                (unsigned)free_bytes,
                (unsigned)KWS_RESTORE_MIN_PHYSICAL_BYTES);
        rtos_delay_milliseconds(200);
        bk_reboot();
        return;
    }
#endif
    kws_restore_now(free_bytes);
#if defined(XIAOTAI_204D1) && defined(XIAOTAI_203D1)
    /* A button session that ended first has already rebuilt the engine. */
    if (byle_kws_is_running() && is_byle_mic_open()) atomic_store(&s_bound209, false);
#endif
#ifdef XIAOTAI_203D1
    X202("kws_done",0,byle_kws_is_running());
#endif
    atomic_store(&s_restore_running, false);
}

#if defined(XIAOTAI_204D1) && defined(XIAOTAI_203D1)
void xiaotai_wake_monitor(uint32_t now, int idle)
{
    static struct kws209_health health;
    if (!idle || !atomic_load(&s_started) || atomic_load(&s_restore_running)) {
        health.watching = 0;
        return;
    }
    int tone = xiaotai_board_tone_active();
    int running = xiaotai_wake_kws_running();
    int bound = atomic_load(&s_bound209);
    struct kws209_counts c = xiaotai_kws_counts;
    unsigned reason = kws209_step(&health, now, running && !tone, bound, c);
    if (reason == KWS209_LIVE) {
        atomic_store(&s_bound209, false);
        X202("kw_live", 0, (int)c.feed);
        reason = 0;
    }
#if defined(XIAOTAI_195D1) && defined(XIAOTAI_DIAG193)
    static uint32_t last;
    if (reason || now - last >= 5000U) {
        char line[160];
        /* Cumulative, wrapping counts. Gated ADC callbacks are a subset. */
        snprintf(line, sizeof(line),
                 "[XK209] %u idle=%d%d%d%d adc=%u gate=%u ans=%u feed=%u run=%u cand=%u pass=%u fix=%u\n",
                 now, running, xiaotai_wake_mic_open(), tone, bound, c.adc, c.gate,
                 c.ans, c.feed, c.run, c.candidate, c.pass, reason);
        x195d_note(line);
        last = now;
    }
#endif
    if (!reason) return;
    int rc = xiaotai_audio_refresh_kws();
    if (rc == 1) {
        health.watching = 0; /* lock busy or prompt just started */
        return;
    }
    kws209_attempted(&health, reason);
    atomic_store(&s_bound209, false);
    X202("kw_refresh", reason, rc);
}
#endif

void xiaotai_wake_start(void)
{
    if (atomic_exchange(&s_started, true)) return;
    int rc = kws_event_handler_register(kws_event_handler);
    if (rc != 0) {
        BK_LOGE(TAG, "kws handler register failed rc=%d\n", rc);
        atomic_store(&s_started, false);
        return;
    }
    BK_LOGI(TAG, "KWS callback registered\n");
    /* Boot default: the wake engine owns the microphone until a product path
     * takes it. Claim it only when the engine is already up, so the arbiter
     * reports a genuine conflict instead of a startup race. */
    if (byle_kws_is_running()) {
        xiaotai_audio_arbiter_note_adc_acquire(XIAOTAI_AUDIO_OWNER_KWS, "boot");
    }
}

int xiaotai_wake_kws_running(void)
{
    return byle_kws_is_running() ? 1 : 0;
}

int xiaotai_wake_mic_open(void)
{
    return is_byle_mic_open() ? 1 : 0;
}

void xiaotai_wake_stop(void)
{
    atomic_store(&s_started, false);
    (void)kws_event_handler_unregister(kws_event_handler);
}
