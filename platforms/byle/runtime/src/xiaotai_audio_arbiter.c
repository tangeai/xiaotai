#include "xiaotai_audio_arbiter.h"

#include "byle_osal.h"
#include "xiaotai_audio.h"
#include "xiaotai_log.h"
#include "xiaotai_wake.h"

#include "board_audio.h"

#include <string.h>

#define TAG "xiaotai_audio_arb"

void xiaotai_audio_arbiter_init(xiaotai_audio_arbiter_t *arbiter)
{
    if (arbiter == NULL) return;
    memset(arbiter, 0, sizeof(*arbiter));
    arbiter->adc = XIAOTAI_AUDIO_OWNER_NONE;
    arbiter->dac = XIAOTAI_AUDIO_OWNER_NONE;
}

const char *xiaotai_audio_owner_name(xiaotai_audio_owner_t owner)
{
    switch (owner) {
    case XIAOTAI_AUDIO_OWNER_KWS: return "kws";
    case XIAOTAI_AUDIO_OWNER_PROMPT: return "prompt";
    case XIAOTAI_AUDIO_OWNER_DIALOGUE: return "dialogue";
    default: return "none";
    }
}

/* The microphone is held by either the wake engine or product media. A prompt
 * never claims it, so it may play while KWS keeps listening. */
bool xiaotai_audio_arbiter_allows_adc(xiaotai_audio_owner_t from,
                                      xiaotai_audio_owner_t to)
{
    if (from == to) return true;
    if (to != XIAOTAI_AUDIO_OWNER_NONE && to != XIAOTAI_AUDIO_OWNER_KWS &&
        to != XIAOTAI_AUDIO_OWNER_DIALOGUE) {
        return false;
    }
    if (from == XIAOTAI_AUDIO_OWNER_NONE) return to != XIAOTAI_AUDIO_OWNER_NONE;
    if (to == XIAOTAI_AUDIO_OWNER_NONE) return true;
    /* KWS <-> media only, and only through the handoff. */
    return (from == XIAOTAI_AUDIO_OWNER_KWS &&
            to == XIAOTAI_AUDIO_OWNER_DIALOGUE) ||
           (from == XIAOTAI_AUDIO_OWNER_DIALOGUE &&
            to == XIAOTAI_AUDIO_OWNER_KWS);
}

/* The output is held by at most one of prompt or media. A prompt may follow
 * media only after media released the output; a prompt may not preempt media. */
bool xiaotai_audio_arbiter_allows_dac(xiaotai_audio_owner_t from,
                                      xiaotai_audio_owner_t to)
{
    if (from == to) return true;
    if (to != XIAOTAI_AUDIO_OWNER_NONE && to != XIAOTAI_AUDIO_OWNER_PROMPT &&
        to != XIAOTAI_AUDIO_OWNER_DIALOGUE) {
        return false;
    }
    if (from == XIAOTAI_AUDIO_OWNER_NONE) return to != XIAOTAI_AUDIO_OWNER_NONE;
    if (to == XIAOTAI_AUDIO_OWNER_NONE) return true;
    return from == XIAOTAI_AUDIO_OWNER_PROMPT &&
           to == XIAOTAI_AUDIO_OWNER_DIALOGUE;
}

bool xiaotai_audio_arbiter_acquire_adc(xiaotai_audio_arbiter_t *arbiter,
                                       xiaotai_audio_owner_t owner,
                                       uint32_t now_ms)
{
    if (arbiter == NULL || owner == XIAOTAI_AUDIO_OWNER_NONE) return false;
    bool legal = xiaotai_audio_arbiter_allows_adc(arbiter->adc, owner);
    if (!legal) arbiter->violations += 1U;
    arbiter->adc = owner;
    arbiter->updated_ms = now_ms;
    arbiter->transitions += 1U;
    arbiter->pending = 0U;
    arbiter->pending_samples = 0U;
    return legal;
}

bool xiaotai_audio_arbiter_acquire_dac(xiaotai_audio_arbiter_t *arbiter,
                                       xiaotai_audio_owner_t owner,
                                       uint32_t now_ms)
{
    if (arbiter == NULL || owner == XIAOTAI_AUDIO_OWNER_NONE) return false;
    bool legal = xiaotai_audio_arbiter_allows_dac(arbiter->dac, owner);
    if (!legal) arbiter->violations += 1U;
    arbiter->dac = owner;
    arbiter->updated_ms = now_ms;
    arbiter->transitions += 1U;
    arbiter->pending = 0U;
    arbiter->pending_samples = 0U;
    return legal;
}

void xiaotai_audio_arbiter_release_adc(xiaotai_audio_arbiter_t *arbiter,
                                       xiaotai_audio_owner_t owner,
                                       uint32_t now_ms)
{
    if (arbiter == NULL) return;
    if (arbiter->adc != owner) {
        /* A stale release means the call sites disagree about ownership; keep
         * the current claim so the next observation still makes sense. */
        arbiter->violations += 1U;
        return;
    }
    arbiter->adc = XIAOTAI_AUDIO_OWNER_NONE;
    arbiter->updated_ms = now_ms;
    arbiter->transitions += 1U;
    arbiter->pending = 0U;
    arbiter->pending_samples = 0U;
}

void xiaotai_audio_arbiter_release_dac(xiaotai_audio_arbiter_t *arbiter,
                                       xiaotai_audio_owner_t owner,
                                       uint32_t now_ms)
{
    if (arbiter == NULL) return;
    if (arbiter->dac != owner) {
        arbiter->violations += 1U;
        return;
    }
    arbiter->dac = XIAOTAI_AUDIO_OWNER_NONE;
    arbiter->updated_ms = now_ms;
    arbiter->transitions += 1U;
    arbiter->pending = 0U;
    arbiter->pending_samples = 0U;
}

uint32_t xiaotai_audio_arbiter_owner_mask(
    const xiaotai_audio_arbiter_t *arbiter,
    const xiaotai_audio_observation_t *now)
{
    if (arbiter == NULL || now == NULL) return 0U;
    uint32_t mask = 0U;
    /* Microphone side. */
    if (arbiter->adc == XIAOTAI_AUDIO_OWNER_KWS) {
        if (!now->kws_running || !now->mic_open) {
            mask |= XIAOTAI_AUDIO_VIOLATION_KWS_LOST;
        }
    } else if (arbiter->adc == XIAOTAI_AUDIO_OWNER_DIALOGUE) {
        if (now->kws_running || now->mic_open) {
            mask |= XIAOTAI_AUDIO_VIOLATION_MIC_LOST;
        }
    }
    /* Output side. */
    if (arbiter->dac != XIAOTAI_AUDIO_OWNER_NONE) {
        if (!now->dac_open) mask |= XIAOTAI_AUDIO_VIOLATION_DAC_CLOSED;
        if (now->pa_muted) mask |= XIAOTAI_AUDIO_VIOLATION_PA_MUTED;
    } else if (now->dac_open) {
        mask |= XIAOTAI_AUDIO_VIOLATION_DAC_STALE;
    }
    (void)0;
    return mask;
}

uint32_t xiaotai_audio_arbiter_sample(xiaotai_audio_arbiter_t *arbiter,
                                      const xiaotai_audio_observation_t *now,
                                      uint32_t now_ms)
{
    if (arbiter == NULL || now == NULL) return 0U;
    uint32_t mask = xiaotai_audio_arbiter_owner_mask(arbiter, now);
    if (mask != (uint32_t)arbiter->pending) {
        arbiter->pending = (uint8_t)mask;
        arbiter->pending_samples = 0U;
        if (mask == 0U) return 0U;
    }
    if (arbiter->pending == 0U) return 0U;
    if (arbiter->pending_samples < XIAOTAI_AUDIO_GUARD_HOLD) {
        ++arbiter->pending_samples;
        if (arbiter->pending_samples < XIAOTAI_AUDIO_GUARD_HOLD) return 0U;
    } else if ((uint32_t)(now_ms - arbiter->updated_ms) <
               XIAOTAI_AUDIO_REPORT_MS) {
        return 0U;
    }
    arbiter->updated_ms = now_ms;
    arbiter->violations += 1U;
    return arbiter->pending;
}

const char *xiaotai_audio_violation_names(uint32_t mask, char *buffer,
                                          unsigned length)
{
    if (buffer == NULL || length == 0U) return "";
    buffer[0] = '\0';
    static const struct {
        uint32_t bit;
        const char *name;
    } names[] = {
        {XIAOTAI_AUDIO_VIOLATION_TRANSITION, "transition"},
        {XIAOTAI_AUDIO_VIOLATION_PA_MUTED, "pa-muted"},
        {XIAOTAI_AUDIO_VIOLATION_DAC_CLOSED, "dac-closed"},
        {XIAOTAI_AUDIO_VIOLATION_ADC_SHARED, "adc-shared"},
        {XIAOTAI_AUDIO_VIOLATION_DAC_STALE, "dac-stale"},
        {XIAOTAI_AUDIO_VIOLATION_KWS_LOST, "kws-lost"},
        {XIAOTAI_AUDIO_VIOLATION_MIC_LOST, "mic-lost"},
    };
    for (size_t index = 0; index < sizeof(names) / sizeof(names[0]); ++index) {
        if ((mask & names[index].bit) == 0U) continue;
        if (buffer[0] != '\0') strncat(buffer, ",", length - strlen(buffer) - 1U);
        strncat(buffer, names[index].name, length - strlen(buffer) - 1U);
    }
    return buffer;
}

/* ---- platform wrapper ---------------------------------------------------- */

static xiaotai_audio_arbiter_t s_arbiter;

/* The claims come from the media worker, the control task and the ASR loop, so
 * the singleton is mutated under a short critical section and logged outside it
 * (the UART write must not run with interrupts masked). */
void xiaotai_audio_arbiter_note_adc_acquire(xiaotai_audio_owner_t owner,
                                            const char *reason)
{
    uint32_t token = rtos_enter_critical();
    xiaotai_audio_owner_t previous = s_arbiter.adc;
    bool legal = xiaotai_audio_arbiter_acquire_adc(&s_arbiter, owner,
                                                   rtos_get_time());
    rtos_exit_critical(token);
    BK_LOGI(TAG, "adc owner=%s previous=%s legal=%d reason=%s\n",
            xiaotai_audio_owner_name(owner),
            xiaotai_audio_owner_name(previous), legal ? 1 : 0,
            reason == NULL ? "" : reason);
}

void xiaotai_audio_arbiter_note_adc_release(xiaotai_audio_owner_t owner,
                                            const char *reason)
{
    uint32_t token = rtos_enter_critical();
    xiaotai_audio_owner_t previous = s_arbiter.adc;
    xiaotai_audio_arbiter_release_adc(&s_arbiter, owner, rtos_get_time());
    rtos_exit_critical(token);
    BK_LOGI(TAG, "adc owner=%s released previous=%s held=%d reason=%s\n",
            xiaotai_audio_owner_name(owner),
            xiaotai_audio_owner_name(previous),
            previous == owner ? 1 : 0, reason == NULL ? "" : reason);
}

void xiaotai_audio_arbiter_note_dac_acquire(xiaotai_audio_owner_t owner,
                                            const char *reason)
{
    uint32_t token = rtos_enter_critical();
    xiaotai_audio_owner_t previous = s_arbiter.dac;
    bool legal = xiaotai_audio_arbiter_acquire_dac(&s_arbiter, owner,
                                                   rtos_get_time());
    rtos_exit_critical(token);
    BK_LOGI(TAG, "dac owner=%s previous=%s legal=%d reason=%s\n",
            xiaotai_audio_owner_name(owner),
            xiaotai_audio_owner_name(previous), legal ? 1 : 0,
            reason == NULL ? "" : reason);
}

void xiaotai_audio_arbiter_note_dac_release(xiaotai_audio_owner_t owner,
                                            const char *reason)
{
    uint32_t token = rtos_enter_critical();
    xiaotai_audio_owner_t previous = s_arbiter.dac;
    xiaotai_audio_arbiter_release_dac(&s_arbiter, owner, rtos_get_time());
    rtos_exit_critical(token);
    BK_LOGI(TAG, "dac owner=%s released previous=%s held=%d reason=%s\n",
            xiaotai_audio_owner_name(owner),
            xiaotai_audio_owner_name(previous),
            previous == owner ? 1 : 0, reason == NULL ? "" : reason);
}

void xiaotai_audio_arbiter_check_platform(void)
{
    xiaotai_audio_observation_t now = {
        .kws_running = xiaotai_wake_kws_running() != 0,
        .mic_open = xiaotai_wake_mic_open() != 0,
        .dac_open = xiaotai_board_audio_dac_open(),
        .pa_muted = xiaotai_board_audio_pa_muted(),
        .audio_running = xiaotai_audio_running(),
    };
    uint32_t token = rtos_enter_critical();
    uint32_t reported = xiaotai_audio_arbiter_sample(&s_arbiter, &now,
                                                     rtos_get_time());
    xiaotai_audio_owner_t adc = s_arbiter.adc;
    xiaotai_audio_owner_t dac = s_arbiter.dac;
    rtos_exit_critical(token);
    if (reported == 0U) return;
    char text[96];
    BK_LOGW(TAG,
            "conflict adc=%s dac=%s violations=%s kws=%d mic=%d dac_open=%d pa_muted=%d running=%d\n",
            xiaotai_audio_owner_name(adc), xiaotai_audio_owner_name(dac),
            xiaotai_audio_violation_names(reported, text, sizeof(text)),
            now.kws_running ? 1 : 0, now.mic_open ? 1 : 0,
            now.dac_open ? 1 : 0, now.pa_muted ? 1 : 0,
            now.audio_running ? 1 : 0);
}

uint32_t xiaotai_audio_arbiter_violation_count(void)
{
    return s_arbiter.violations;
}

xiaotai_audio_owner_t xiaotai_audio_arbiter_adc_owner(void)
{
    uint32_t token = rtos_enter_critical();
    xiaotai_audio_owner_t owner = s_arbiter.adc;
    rtos_exit_critical(token);
    return owner;
}

xiaotai_audio_owner_t xiaotai_audio_arbiter_dac_owner(void)
{
    uint32_t token = rtos_enter_critical();
    xiaotai_audio_owner_t owner = s_arbiter.dac;
    rtos_exit_critical(token);
    return owner;
}