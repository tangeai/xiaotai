// SPDX-License-Identifier: MIT
#include "xiaotai/terminal/record_actions.h"

xt_record_effect_t xt_record_action(const rec_view_t *view, rec_action_t action,
                                    bool held, bool stopped, bool choice_pending)
{
    switch (view->state) {
    case REC_PREPARE:
        return held && !stopped ? XT_RECORD_UPLOAD : XT_RECORD_NONE;
    case REC_CAPTURING:
    case REC_PAUSED:
        if (stopped) break;
        if (held || action == REC_FINISH) return XT_RECORD_UPLOAD;
        if (view->state == REC_CAPTURING && action == REC_PAUSE) return XT_RECORD_PAUSE;
        if (view->state == REC_PAUSED && action == REC_RESUME) return XT_RECORD_RESUME;
        break;
    case REC_PENDING:
    case REC_FAILED:
    case REC_SAVE_FAILED:
    case REC_DAMAGED:
        if (choice_pending) break;
        if (held) action = view->retry ? REC_SEND : REC_BACK;
        if (view->confirm) {
            if (action == REC_DISCARD_YES) return XT_RECORD_DELETE;
            if (action == REC_DISCARD_NO) return XT_RECORD_KEEP;
            break;
        }
        if (action == REC_BACK) return XT_RECORD_CLOSE;
        if (action == REC_SEND && view->retry) return XT_RECORD_RETRY;
        if ((view->retry || view->state == REC_DAMAGED) && action == REC_DISCARD)
            return XT_RECORD_CONFIRM;
        break;
    default:
        break;
    }
    return XT_RECORD_NONE;
}
