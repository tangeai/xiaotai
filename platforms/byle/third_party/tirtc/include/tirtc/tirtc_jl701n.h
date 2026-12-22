#ifndef TIRTC_JL701N_H
#define TIRTC_JL701N_H
#include "tiRTC.h"
/* Release builds default to silent. TiRtcLogSetLevel enables at most errors
 * and warnings. Transport traces are excluded even for levels above 10. */
#ifdef __cplusplus
extern "C" {
#endif
/* Optional. Bytes per TGTRP RTC thread, zero restores the 32 KiB default.
 * Call serially before TiRtcInit. Do not change while the SDK is running. */
void tgtrp_set_thread_stack_size(uint32_t stack_size);

/* From a single maintenance task, periodically reclaim exited RTC threads.
 * Never call in interrupt context. Keep servicing after session shutdown. */
void byle_thread_reap_finished(void);
#ifdef __cplusplus
}
#endif
#endif
