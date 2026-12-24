// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/framework.h"
#include "xiaotai/connectivity.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const XtConnectivity *wifi;
    uint32_t ring_timeout_ms;
    /* Starts at the owner's decision, including handover, transport and media. */
    uint32_t answer_timeout_ms;
    bool vision_monitor, sound_monitor, wakeword;
} XtTerminalConfig;
int xt_terminal_prepare(const XtTerminalConfig *config);
const xiaotai_module_t *xt_terminal_module(void);
/* Zero is offline. A new address generation retires the previous cloud login,
 * even if the producer coalesced a brief loss and recovery into one update. */
void xt_terminal_network(uint32_t generation,const char *fingerprint);
void xt_terminal_request_stop(void);
bool xt_terminal_idle(void);
void xt_terminal_release(void);

#ifdef __cplusplus
}
#endif
