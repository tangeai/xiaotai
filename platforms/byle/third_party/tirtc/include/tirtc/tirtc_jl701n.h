#ifndef TIRTC_JL701N_H
#define TIRTC_JL701N_H
#include "tiRTC.h"
/* The Byle builder's compact log profile is silent by default.
 * TiRtcLogSetLevel enables at most errors and warnings. Levels above 10
 * cannot enable transport traces. RELEASE=y alone does not select this profile. */
#ifdef __cplusplus
extern "C" {
#endif
/* Optional. Bytes per TGTRP RTC thread, zero restores the 32 KiB default.
 * Call serially before TiRtcInit. Do not change while the SDK is running. */
void tgtrp_set_thread_stack_size(uint32_t stack_size);

/* Optional compatibility hook. TgSysAdpt automatically reclaims detached
 * threads after they exit. Call only from task context. */
void byle_thread_reap_finished(void);
#ifdef __cplusplus
}
#endif
#endif
