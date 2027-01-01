// SPDX-License-Identifier: MIT
#include "../sense/local.h"
#include "xiaotai/port/os.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

static unsigned stack_bytes;
xiaotai_err_t __real_xiaotai_task_create(const xiaotai_task_config_t *, xiaotai_task_t *);
xiaotai_err_t __wrap_xiaotai_task_create(const xiaotai_task_config_t *cfg, xiaotai_task_t *task)
{
    if (!strcmp(cfg->name, "pcm_observer")) stack_bytes = cfg->stack_bytes;
    return __real_xiaotai_task_create(cfg, task);
}

int main(void)
{
    xiaotai_media_local_options_t opts = {
        .version = XIAOTAI_MEDIA_LOCAL_VERSION, .bytes = sizeof(opts),
        .flags = XIAOTAI_MEDIA_LOCAL_SCORES, .threshold_ppm = 850000};
    xt_local_prepare(1, &(xiaotai_media_config_t){.capture = true});
    CHECK(xiaotai_media_enable_local(1, &opts) == XIAOTAI_MEDIA_UNSUPPORTED);
    CHECK(!stack_bytes);
    opts.flags = XIAOTAI_MEDIA_LOCAL_CLIPS;
    opts.max_samples = XIAOTAI_MEDIA_CLIP_MIN_SAMPLES;
    opts.threshold_ppm = 0;
    CHECK(!xiaotai_media_enable_local(1, &opts));
    CHECK(stack_bytes == 512u * 1024u);
    CHECK(!xt_sense_stop(2000));
    return 0;
}
