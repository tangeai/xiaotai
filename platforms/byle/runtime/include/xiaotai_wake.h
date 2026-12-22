#ifndef XIAOTAI_WAKE_H
#define XIAOTAI_WAKE_H

/* ACE86S wake bridge: Byle KWS engine produces the wake event; XiaoTai owns
 * the AI session. The KWS engine is paused while XiaoTai owns the microphone
 * and restarted when the session returns to idle. */

#include <stdint.h>

#if defined(XIAOTAI_204D1) && defined(XIAOTAI_203D1)
#include "xiaotai_kws_health.h"
extern volatile struct kws209_counts xiaotai_kws_counts;
void xiaotai_wake_bound(void);
void xiaotai_wake_monitor(uint32_t now, int idle);
int xiaotai_audio_refresh_kws(void);
#endif

void xiaotai_wake_start(void);
void xiaotai_wake_stop(void);
/* Called by the SDK's ASR task around its recognizer loop. */
int xiaotai_wake_run_kws(int (*run)(void));
int xiaotai_wake_release_mic(void);

/* Board stop only arms the restore: the vendor wake-up path reopens the AEC
 * (ansA) and the recognizer buffer, which is a one-shot allocation larger than
 * the free page pool left by the previous session. The control task drains it
 * from xiaotai_wake_service_restore() once the close path has settled. */
void xiaotai_wake_restore_mic(void);
/* Drop a pending restore; the caller is taking the microphone back. */
void xiaotai_wake_cancel_restore(void);
/* Bounded restore: performs it when the BR28 page pool can hold the allocation,
 * otherwise gives up with a controlled reboot before the SDK page assert. */
void xiaotai_wake_service_restore(uint32_t now_ms);

/* Audio-arbiter observation: what the wake engine actually looks like.
 * Deliberately `int` rather than `bool`: the SDK's own headers typedef a
 * different `bool`, and pulling in <stdbool.h> here broke its compilation units
 * when this header is included from byle_kws_app.c. */
int xiaotai_wake_kws_running(void);
int xiaotai_wake_mic_open(void);

#endif
