// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/terminal/record_view.h"

typedef enum {
    XT_RECORD_NONE, XT_RECORD_UPLOAD, XT_RECORD_PAUSE, XT_RECORD_RESUME,
    XT_RECORD_CLOSE, XT_RECORD_RETRY, XT_RECORD_CONFIRM,
    XT_RECORD_KEEP, XT_RECORD_DELETE
} xt_record_effect_t;

/* Pure decision. The caller applies exactly one effect in the same
 * critical section that supplied the view. The physical key cannot delete. */
xt_record_effect_t xt_record_action(const rec_view_t *view, rec_action_t action,
                                    bool held, bool stopped, bool choice_pending);
