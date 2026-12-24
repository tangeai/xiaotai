// SPDX-License-Identifier: MIT
#include "xiaotai/vision.h"
#include "xiaotai/hal.h"
#include "xiaotai/inference.h"
#include "xiaotai/port/worker.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/mem.h"
#include "vision_rules.h"
#include "vision_flame.h"
#include <errno.h>
#include <stdatomic.h>
#include <string.h>

enum { VISION_CAMERA_WIDTH=640, VISION_CAMERA_HEIGHT=480, SAMPLE_MS=250,
       FIRST_FRAME_MS=10000, FRAME_GAP_MS=2500 };
#define PIXELS (VISION_CAMERA_WIDTH*VISION_CAMERA_HEIGHT)
static struct {
    xt_worker_t *worker;
    xiaotai_signal_t signal;
    xiaotai_mutex_t mutex;
    atomic_bool stop,cancel;
    atomic_uint generation;
    VisionMonitorSnapshot snapshot;
    uint32_t published;
} vision;
static bool done(void)
{
    return atomic_load(&vision.stop) || atomic_load(&vision.cancel);
}
static void publish(uint32_t gen,VisionMonitorSnapshot v)
{
    if (!xiaotai_mutex_lock(&vision.mutex,XIAOTAI_WAIT_FOREVER)) return;
    v.enabled=1;
    vision.snapshot=v;
    vision.published=gen;
    xiaotai_mutex_unlock(&vision.mutex);
}
static uint64_t now_ms(void) { return (uint64_t)xiaotai_time_us()/1000; }

static uint8_t clip_byte(int n) { return n < 0 ? 0 : n > 255 ? 255 : (uint8_t)n; }

static void nv12_to_rgb(const uint8_t *nv12, uint8_t *rgb) {
    const uint8_t *chroma = nv12 + VISION_CAMERA_WIDTH * VISION_CAMERA_HEIGHT;
    for (unsigned y = 0; y < VISION_CAMERA_HEIGHT; y++) {
        const uint8_t *uv = chroma + y / 2 * VISION_CAMERA_WIDTH;
        for (unsigned x = 0; x < VISION_CAMERA_WIDTH; x += 2) {
            int u = (int)uv[x] - 128, v = (int)uv[x + 1] - 128;
            int r = 409 * v + 128, g = -100 * u - 208 * v + 128, b = 516 * u + 128;
            for (unsigned i = 0; i < 2; i++) {
                int y8 = 298 * ((int)*nv12++ - 16);
                *rgb++ = clip_byte((y8 + r) >> 8);
                *rgb++ = clip_byte((y8 + g) >> 8);
                *rgb++ = clip_byte((y8 + b) >> 8);
            }
        }
    }
}

static unsigned percent(float score) {
    return (unsigned)(score * 100 + .5f);
}


static int read_rgb(const xiaotai_camera_t *cam,uint8_t *rgb)
{
    xiaotai_camera_frame_t frame={0};
    int rc=cam->borrow(cam->self,&frame);
    if (rc) return rc==XIAOTAI_ERR_NOT_FOUND?-EAGAIN:-EIO;
    if (frame.format!=XIAOTAI_CAMERA_NV12 || frame.width!=VISION_CAMERA_WIDTH ||
        frame.height!=VISION_CAMERA_HEIGHT || frame.rows!=VISION_CAMERA_HEIGHT ||
        frame.size!=PIXELS*3/2 || !frame.data) rc=-EMSGSIZE;
    else nv12_to_rgb(frame.data,rgb);
    if (cam->release(cam->self,&frame)) return -EIO;
    return rc;
}
static int sample(uint32_t gen,const xiaotai_camera_t *cam,uint8_t *rgb)
{
    const xiaotai_camera_mode_t mode={.format=XIAOTAI_CAMERA_NV12,
        .width=VISION_CAMERA_WIDTH,.height=VISION_CAMERA_HEIGHT,.fps=4};
    if (cam->set_power(cam->self,true)) return -EIO;
    if (done()) {
        (void)cam->set_power(cam->self,false);
        return 0;
    }
    const xiaotai_err_t opened=cam->open(cam->self,&mode);
    if (opened) {
        /* INVALID_STATE reports an existing session, not our partial open. */
        if (opened!=XIAOTAI_ERR_INVALID_STATE) (void)cam->close(cam->self);
        (void)cam->set_power(cam->self,false);
        return -EIO;
    }
    VisionRules rules;
    VisionFlame flame;
    vision_rules_reset(&rules);
    vision_flame_reset(&flame);
    xt_detector_t *model=NULL;
    int model_error=0;
    VisionMonitorSnapshot v={.state=VISION_ACTIVE,.flame_available=1};
    /* The camera may take ownership from a resident producer on its
     * first borrow. Poll in cancellable slices and keep the shorter
     * no-progress limit for an already running stream. */
    uint64_t deadline=now_ms()+FIRST_FRAME_MS;
    int rc=0;
    while (!done()) {
        uint64_t start=now_ms();
        rc=read_rgb(cam,rgb);
        if (rc==-EAGAIN && now_ms()<deadline) {
            (void)xiaotai_signal_take(&vision.signal,35);
            continue;
        }
        if (rc || done()) break;
        /* Do not compete with the previous producer for DMA memory.
         * read_rgb has copied and returned the first successful loan. */
        if (!v.frames) {
            model_error=xt_detector_open(&model);
            if (done()) break;
        }
        uint64_t now=now_ms();
        deadline=now+FRAME_GAP_MS;
        xt_detection_t people[XT_DETECTIONS_MAX];
        int count=model?xt_detector_run(model,rgb,VISION_CAMERA_WIDTH,VISION_CAMERA_HEIGHT,people):0;
        if (count<0) {
            model_error=count;
            xt_detector_close(&model);
            count=0;
        }
        float fire=vision_flame_update(&flame,rgb,VISION_CAMERA_WIDTH,VISION_CAMERA_HEIGHT);
        vision_rules_update(&rules,now,people,(size_t)count,fire);
        v.flame_confirmed=vision_flame_confirm_alarm(&flame,now);
        if (!flame.alarm_same_source) v.same_source_fire_ms=0;
        if (v.flame_confirmed) v.same_source_fire_ms=now;
        ++v.frames;
        v.flame_motion_frames+=(flame.activity&1u)!=0;
        v.flame_evidence_frames+=fire>0.f;
        v.flame_confirmed_frames+=v.flame_confirmed!=0;
        v.flame_candidate_percent=percent(flame.candidate_score);
        v.flame_evidence_percent=percent(fire);
        v.flame_alarm_frames=flame.alarm_frames;
        v.flame_detected=rules.flame_detected || v.flame_confirmed;
        v.fall_available=model!=NULL;
        v.fall_percent=percent(rules.fall_score);
        v.fall_suspected=rules.fall_suspected;
        v.fall_confirmed=model && rules.fall_confirmed;
        v.error=model_error;
        v.sample_ms=now;
        if (!done()) publish(gen,v);
        uint64_t elapsed=now_ms()-start;
        if (!done()) (void)xiaotai_signal_take(&vision.signal,elapsed<SAMPLE_MS?SAMPLE_MS-(unsigned)elapsed:1);
    }
    xt_detector_close(&model);
    (void)cam->close(cam->self);
    (void)cam->set_power(cam->self,false);
    return rc;
}
static void run(void *ctx)
{
    (void)ctx;
    while (!atomic_load(&vision.stop)) {
        uint32_t g=atomic_load(&vision.generation);
        if (!g) { (void)xiaotai_signal_take(&vision.signal,XIAOTAI_WAIT_FOREVER); continue; }
        const xiaotai_camera_t *cam=xiaotai_hal_camera(0);
        uint8_t *rgb=xiaotai_mem_alloc(XIAOTAI_MEM_BULK,PIXELS*3);
        int rc=!cam?-ENODEV:!rgb?-ENOMEM:0;
        for (unsigned attempt=0;cam && rgb && !done() && attempt<2;++attempt) {
            publish(g,(VisionMonitorSnapshot){.state=VISION_STARTING});
            rc=sample(g,cam,rgb);
            if (!rc || done()) break;
            if (!attempt) (void)xiaotai_signal_take(&vision.signal,SAMPLE_MS);
        }
        if (rgb) xiaotai_mem_free(rgb);
        if (rc && !done()) {
            publish(g,(VisionMonitorSnapshot){.state=VISION_ERROR,.error=rc});
            while (!done()) (void)xiaotai_signal_take(&vision.signal,1000);
        }
        atomic_store(&vision.generation,0);
    }
}
int xt_vision_init(void)
{
    if (vision.worker) return -EALREADY;
    atomic_store(&vision.generation,0);
    atomic_store(&vision.stop,false);
    vision.published=0;
    int rc=xiaotai_mutex_init(&vision.mutex);
    if (rc) return rc;
    rc=xiaotai_signal_init(&vision.signal);
    if (!rc) {
        rc=xt_worker_start(&vision.worker,run,NULL,512*1024,XT_WORKER_NORMAL);
        if (!rc) return 0;
        xiaotai_signal_deinit(&vision.signal);
    }
    xiaotai_mutex_deinit(&vision.mutex);
    return rc;
}
int xt_vision_begin(uint32_t g)
{
    if (!g || !vision.worker) return -EINVAL;
    if (!xt_vision_idle()) return -EBUSY;
    atomic_store(&vision.cancel,false);
    atomic_store(&vision.generation,g);
    xiaotai_signal_give(&vision.signal);
    return 0;
}
bool xt_vision_idle(void) { return !atomic_load(&vision.generation); }
void xt_vision_end(uint32_t g)
{
    if (!g || g!=atomic_load(&vision.generation)) return;
    atomic_store(&vision.cancel,true);
    xiaotai_signal_give(&vision.signal);
}
bool xt_vision_read(uint32_t g,VisionMonitorSnapshot *v)
{
    if (!v || !g || g!=atomic_load(&vision.generation) || !xiaotai_mutex_lock(&vision.mutex,0)) return false;
    bool valid=g==vision.published;
    if (valid) *v=vision.snapshot;
    xiaotai_mutex_unlock(&vision.mutex);
    return valid;
}
void xt_vision_shutdown(void)
{
    if (!vision.worker) return;
    atomic_store(&vision.stop,true);
    xiaotai_signal_give(&vision.signal);
    xt_worker_join(&vision.worker);
    xiaotai_signal_deinit(&vision.signal);
    xiaotai_mutex_deinit(&vision.mutex);
    atomic_store(&vision.generation,0);
}
