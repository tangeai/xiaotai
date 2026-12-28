// SPDX-License-Identifier: MIT
#include "xiaotai/cloud_service.h"
#include "xiaotai/framework.h"
#include "xiaotai/media_control.h"
#include "xiaotai/port/os.h"
#include "xiaotai/resource_lease.h"

#include <assert.h>
#include <stdlib.h>

/* The real cloud session starts one scheduler during setup. No request under
 * test may spawn another worker, start a timer, take a lease or start I/O. */
bool allow_setup;
xiaotai_err_t __real_xiaotai_task_create(const xiaotai_task_config_t *, xiaotai_task_t *);

xiaotai_err_t __wrap_xiaotai_task_create(const xiaotai_task_config_t *config, xiaotai_task_t *task)
{
    assert(allow_setup);
    return __real_xiaotai_task_create(config, task);
}

xiaotai_err_t __wrap_xiaotai_timer_start(uint32_t ms, xiaotai_timer_fn_t fn, void *ctx, uint32_t *id)
{
    (void)ms;
    (void)fn;
    (void)ctx;
    (void)id;
    abort();
}

xiaotai_err_t __wrap_xiaotai_lease_request(const xiaotai_lease_request_t *req, xiaotai_lease_key_t *out)
{
    (void)req;
    (void)out;
    abort();
}

xiaotai_err_t __wrap_xiaotai_cloud_service_rtc_start(xiaotai_cloud_service_session *s,
                                                     xiaotai_cloud_service_rtc_mode mode, uint64_t gen)
{
    (void)s;
    (void)mode;
    (void)gen;
    abort();
}

xiaotai_media_status_t __wrap_xiaotai_media_prepare_profile(uint64_t gen, const xiaotai_media_config_t *cfg,
                                                            xiaotai_playback_policy_t policy, xiaotai_h264_profile_t h264)
{
    (void)gen;
    (void)cfg;
    (void)policy;
    (void)h264;
    abort();
}

xiaotai_media_status_t __wrap_xiaotai_media_start(uint64_t gen)
{
    (void)gen;
    abort();
}
