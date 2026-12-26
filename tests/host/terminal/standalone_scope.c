// SPDX-License-Identifier: MIT
// Standalone worker replays link task_scope.c without a framework loop.
// They join their own workers and never run on a framework owner thread.
#include "xiaotai/framework.h"

bool xiaotai_on_owner(void)
{
    return false;
}
