#ifndef APP_PCM_BROKER_H
#define APP_PCM_BROKER_H
#include "rv1106_media.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Application consumers share the one platform microphone reader. These are
 * fixed slots, not SDK/media owners, and have independent user permission. */
typedef enum { APP_PCM_RECOGNITION=0, APP_PCM_KWS=1 } AppPcmConsumer;

/* Call from a service worker, never from an observer. The observer may only
 * bounded-copy the borrowed frame; no inference, I/O, media calls or waits.
 * OFF revokes its slot before waiting and drains callbacks before returning.
 * Another slot remains live. A later concurrent request for the same slot may
 * supersede this operation (-ECANCELED); consumers should normally serialize
 * their own commands. The API allocates no memory and starts no extra reader. */
int app_pcm_broker_set(AppPcmConsumer consumer,int enabled,
                       Rv1106PcmObserver observer,void *context);
#ifdef __cplusplus
}
#endif
#endif
