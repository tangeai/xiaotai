// SPDX-License-Identifier: MIT
#include "xiaotai/terminal/record_actions.h"

xt_record_effect_t xt_record_action(const xt_record_control_t *view, xt_record_input_t action,
                                    bool held, bool stopped, bool choice_pending)
{
    switch (view->state) {
    case XT_PHASE_PREPARE:
        return held && !stopped ? XT_RECORD_UPLOAD : XT_RECORD_NONE;
    case XT_PHASE_CAPTURING:
    case XT_PHASE_PAUSED:
        if (stopped) break;
        if (held || action == XT_INPUT_FINISH) return XT_RECORD_UPLOAD;
        if (view->state == XT_PHASE_CAPTURING && action == XT_INPUT_PAUSE) return XT_RECORD_PAUSE;
        if (view->state == XT_PHASE_PAUSED && action == XT_INPUT_RESUME) return XT_RECORD_RESUME;
        break;
    case XT_PHASE_PENDING:
    case XT_PHASE_DAMAGED:
        if (choice_pending) break;
        if (held) action = view->retry ? XT_INPUT_SEND : XT_INPUT_BACK;
        if (view->confirm) {
            if (action == XT_INPUT_DISCARD_YES) return XT_RECORD_DELETE;
            if (action == XT_INPUT_DISCARD_NO) return XT_RECORD_KEEP;
            break;
        }
        if (action == XT_INPUT_BACK) return XT_RECORD_CLOSE;
        if (action == XT_INPUT_SEND && view->retry) return XT_RECORD_RETRY;
        if ((view->retry || view->state == XT_PHASE_DAMAGED) && action == XT_INPUT_DISCARD)
            return XT_RECORD_CONFIRM;
        break;
    default:
        break;
    }
    return XT_RECORD_NONE;
}
