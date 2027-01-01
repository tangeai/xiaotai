// SPDX-License-Identifier: MIT
#include "xiaotai/board_ops.h"
#include "xiaotai/media_control.h"
#include "xiaotai/port/os.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

static unsigned stack_bytes, priority;
static xiaotai_mem_kind_t stack;
static bool external, reject, refuse_priority;
xiaotai_err_t __wrap_xiaotai_task_set_current_priority(unsigned level, unsigned *previous)
{
    CHECK(!previous && level == 3);
    if (refuse_priority) return XIAOTAI_FAIL;
    priority = level;
    return XIAOTAI_OK;
}
bool __wrap_xiaotai_mem_has_external(void) { return external; }
static xiaotai_err_t open_input(void *p) { (void)p; return reject ? XIAOTAI_FAIL : XIAOTAI_OK; }
xiaotai_err_t __real_xiaotai_task_create(const xiaotai_task_config_t *, xiaotai_task_t *);
xiaotai_err_t __wrap_xiaotai_task_create(const xiaotai_task_config_t *cfg, xiaotai_task_t *task)
{
    if (!strcmp(cfg->name, "pcm_observer")) {
        stack_bytes = cfg->stack_bytes;
        CHECK(cfg->priority == 15);
        priority = 0;
        stack = cfg->stack;
    }
    return __real_xiaotai_task_create(cfg, task);
}

static xiaotai_err_t ok(void *p) { (void)p; return XIAOTAI_OK; }
static xiaotai_err_t record(void *p, void *data, size_t bytes, size_t *got)
{
    (void)p;
    xiaotai_delay_ms(10);
    memset(data, 0, bytes);
    ((int16_t *)data)[1] = 500;
    *got = bytes;
    return XIAOTAI_OK;
}

static const xiaotai_audio_input_t *input(void *p, size_t i)
{
    (void)p;
    static const xiaotai_audio_input_t mic = {
        .desc = {.rate_hz = 16000, .channels = 2, .encoding = XIAOTAI_AUDIO_PCM16,
                 .roles = {XIAOTAI_CHANNEL_UNUSED, XIAOTAI_CHANNEL_MIC}},
        .info = {.read_timeout_ms = 100, .settle_ms = 40},
        .open = open_input, .close = ok, .read = record};
    return i ? NULL : &mic;
}

const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static const xiaotai_board_ops_t board = {.audio_input = input};
    return &board;
}

int main(void)
{
    CHECK(!xiaotai_hal_init());
    const xiaotai_media_local_options_t opts = {
        .version = XIAOTAI_MEDIA_LOCAL_VERSION, .bytes = sizeof(opts),
        .flags = XIAOTAI_MEDIA_LOCAL_SCORES, .threshold_ppm = 850000};
    for (unsigned g = 1; g <= 2; ++g) {
        external = g == 2;
        CHECK(!xiaotai_media_prepare(g, &(xiaotai_media_config_t){.capture = true}));
        xiaotai_media_local_options_t clips = opts;
        clips.flags |= XIAOTAI_MEDIA_LOCAL_CLIPS;
        clips.max_samples = XIAOTAI_MEDIA_CLIP_MIN_SAMPLES;
        CHECK(xiaotai_media_enable_local(g, &clips) == XIAOTAI_MEDIA_UNSUPPORTED);
        refuse_priority = true;
        CHECK(xiaotai_media_enable_local(g, &opts) == XIAOTAI_MEDIA_IO);
        refuse_priority = false;
        CHECK(!xiaotai_media_enable_local(g, &opts));
        CHECK(stack_bytes == 16384);
        CHECK(xiaotai_media_enable_loopback(g, true, false) == XIAOTAI_MEDIA_STATE);
        reject = true;
        CHECK(xiaotai_media_start(g) != XIAOTAI_MEDIA_OK);
        xiaotai_media_local_status_t failed = {0};
        CHECK(xiaotai_media_get_local_status(g, &failed) == XIAOTAI_MEDIA_STATE);
        reject = false;
        CHECK(!xiaotai_media_start(g));
        CHECK(priority > 0 && priority < 5);
        CHECK(stack == (external ? XIAOTAI_MEM_BULK : XIAOTAI_MEM_INTERNAL));
        CHECK(xiaotai_media_set_capture(g, true) == XIAOTAI_MEDIA_STATE);
        xiaotai_media_local_status_t s = {0};
        for (unsigned i = 0; !s.detections && i < 200; ++i) {
            xiaotai_delay_ms(10);
            CHECK(!xiaotai_media_get_local_status(g, &s));
        }
        CHECK(s.generation == g && s.scores && s.detections == 1);
        CHECK(!xiaotai_media_stop(g, 0));
        CHECK(xiaotai_media_get_local_status(g, &s) == XIAOTAI_MEDIA_STATE);
    }
    return 0;
}
