// SPDX-License-Identifier: MIT
#include "xiaotai/cloud_service.h"
#include "xiaotai/framework.h"

#include <assert.h>
#include <string.h>

xiaotai_err_t __real_xiaotai_event_subscribe(const char *name, xiaotai_event_fn_t handler, void *ctx);

xiaotai_err_t __wrap_xiaotai_event_subscribe(const char *name, xiaotai_event_fn_t handler, void *ctx)
{
    assert(strcmp(name, XIAOTAI_EVENT_CLOUD_SERVICE_CALL_SIGNAL));
    assert(strcmp(name, XIAOTAI_EVENT_CLOUD_SERVICE_VOIP_SIGNAL));
    assert(strcmp(name, XIAOTAI_EVENT_CLOUD_SERVICE_ROOM_SIGNAL));
    assert(strcmp(name, XIAOTAI_EVENT_CLOUD_SERVICE_RTC));
    assert(strcmp(name, XIAOTAI_EVENT_CLOUD_SERVICE_RTC_COMMAND));
    assert(strcmp(name, XIAOTAI_EVENT_CLOUD_SERVICE_RTC_KEY));
    return __real_xiaotai_event_subscribe(name, handler, ctx);
}
