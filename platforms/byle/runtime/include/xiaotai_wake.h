#ifndef XIAOTAI_WAKE_H
#define XIAOTAI_WAKE_H

/* ACE86S wake bridge: Byle KWS engine produces the wake event; XiaoTai owns
 * the AI session. The KWS engine is paused while XiaoTai owns the microphone
 * and restarted when the session returns to idle. */

void xiaotai_wake_start(void);
void xiaotai_wake_stop(void);

#endif
