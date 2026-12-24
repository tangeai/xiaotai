// SPDX-License-Identifier: MIT
/* Sensors and transport are outside this owner test. */
#include "xiaotai/listener.h"
#include "xiaotai/vision.h"
#include "xiaotai/analysis_service.h"
#include "xiaotai/port/os.h"
#include <assert.h>
#include <stdatomic.h>
#include <string.h>
#include <errno.h>

atomic_bool hold_snapshot;
atomic_uint skipped_snapshot;
static uint32_t vision;
static xt_listener_config_t listener;
static XtAnalysisEvent reply;
static bool pending;
atomic_uint analysis_calls;
atomic_bool fake_incident;
int xt_vision_begin(uint32_t g) { assert(g && !vision); vision=g; return 0; }
bool xt_vision_idle(void) { return !vision; }
void xt_vision_end(uint32_t g) { if (vision==g) vision=0; }
bool xt_vision_read(uint32_t g,VisionMonitorSnapshot *v)
{
    if (g!=vision || !g) return false;
    uint64_t now=(uint64_t)xiaotai_time_us()/1000;
    *v=(VisionMonitorSnapshot){.state=VISION_ACTIVE,.sample_ms=now,.enabled=1,.flame_available=1};
    if (atomic_load(&fake_incident)) { v->flame_detected=v->flame_confirmed=1; v->same_source_fire_ms=now; }
    return true;
}
bool xt_listener_idle(void) { return !listener.generation; }
int xt_listener_configure(const xt_listener_config_t *cfg) { listener=*cfg; return 0; }
bool xt_listener_read(uint32_t g,xt_listener_status_t *out)
{
    if (!g || g!=listener.generation) return false;
    if (atomic_load(&hold_snapshot)) { ++skipped_snapshot; return false; }
    *out=(xt_listener_status_t){.generation=g,.state=XT_CAPTURE_LISTENING,.sequence=1};
    return true;
}
bool xt_listener_take(xt_clip_t *clip) { (void)clip;return false; }
void xt_listener_release(xt_clip_t *clip) { (void)clip; }
void xt_listener_observe(const xt_pcm_observation_t *o) { (void)o; }
int xt_listener_speak(uint32_t g,uint8_t *data,size_t size)
{ (void)g;(void)data;(void)size;return -ENOSYS; }
void xt_listener_silence(void) {}
int xt_analysis_submit(const XtAnalysisJob *q)
{
    assert(q->op==XT_ANALYSIS_CONFIG && !pending);
    ++analysis_calls;
    reply=(XtAnalysisEvent){.epoch=q->epoch,.serial=q->serial,.op=q->op,.status=200,
        .config={.effective_enabled=1,.valid=1,.revision=72,.cap_samples=320000,
            .scheme_count=1,.text_capable=1,.monthly_limit=100}};
    pending=true;
    return 0;
}
void xt_analysis_cancel(void) {}
uint32_t xt_analysis_progress(void) { return 0; }
XtAnalysisEvent *xt_analysis_next(void) { return pending?&reply:NULL; }
void xt_analysis_release(XtAnalysisEvent *e) { assert(e==&reply); pending=false; }
