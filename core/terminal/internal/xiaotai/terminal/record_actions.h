// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>

/* Business input only. Pending audio and retriable errors have the same
 * controls. Corrupt audio also allows an explicit discard without a retry. */
typedef enum {
    XT_PHASE_IDLE, XT_PHASE_PREPARE, XT_PHASE_CAPTURING, XT_PHASE_PAUSED,
    XT_PHASE_PENDING, XT_PHASE_DAMAGED
} xt_record_phase_t;

typedef struct {
    xt_record_phase_t state;
    bool retry, confirm;
} xt_record_control_t;

typedef enum {
    XT_INPUT_NONE, XT_INPUT_SEND, XT_INPUT_BACK, XT_INPUT_DISCARD,
    XT_INPUT_DISCARD_YES, XT_INPUT_DISCARD_NO, XT_INPUT_PAUSE,
    XT_INPUT_RESUME, XT_INPUT_FINISH
} xt_record_input_t;

typedef enum {
    XT_RECORD_NONE, XT_RECORD_UPLOAD, XT_RECORD_PAUSE, XT_RECORD_RESUME,
    XT_RECORD_CLOSE, XT_RECORD_RETRY, XT_RECORD_CONFIRM,
    XT_RECORD_KEEP, XT_RECORD_DELETE
} xt_record_effect_t;

/* Pure decision. The caller applies exactly one effect in the same
 * critical section that supplied the view. The physical key cannot delete. */
xt_record_effect_t xt_record_action(const xt_record_control_t *view, xt_record_input_t action,
                                    bool held, bool stopped, bool choice_pending);
