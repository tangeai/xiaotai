// SPDX-License-Identifier: MIT
#include "xiaotai/vision.h"
#include "xiaotai/hal.h"
#include "xiaotai/inference.h"
#include "xiaotai/port/os.h"
#include "../../desk/companion/vision_alarm.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
static atomic_uint opens,loans,closes;
static atomic_bool fail,delayed;
static atomic_uint returns,detector_calls,probes;
static int64_t available_at;
int __real_xt_detector_open(xt_detector_t **model);
int __wrap_xt_detector_open(xt_detector_t **model)
{
    /* A backend can acquire its physical camera at first borrow. A detector
     * must not compete with its previous owner or hold a borrowed buffer. */
    assert(returns>detector_calls && !loans && opens==closes+1);
    ++detector_calls;
    return __real_xt_detector_open(model);
}
static uint8_t buffer[640*480*3/2];
static xiaotai_err_t power(void *self,bool on) { (void)self; (void)on; return 0; }
static xiaotai_err_t open_camera(void *self,const xiaotai_camera_mode_t *mode)
{
    (void)self;
    assert(mode->format==XIAOTAI_CAMERA_NV12 && mode->width==640 && mode->height==480);
    assert(opens==closes && !loans);
    if (fail) return XIAOTAI_ERR_INVALID_STATE;
    available_at=xiaotai_time_us()+(delayed?2700000:0);
    ++opens;
    return 0;
}
static xiaotai_err_t borrow(void *self,xiaotai_camera_frame_t *frame)
{
    (void)self;
    assert(!loans && opens==closes+1);
    ++probes;
    if (xiaotai_time_us()<available_at) return XIAOTAI_ERR_NOT_FOUND;
    *frame=(xiaotai_camera_frame_t){.data=buffer,.width=640,.height=480,
        .rows=480,.format=XIAOTAI_CAMERA_NV12,.size=sizeof(buffer)};
    ++loans;
    return 0;
}
static xiaotai_err_t give(void *self,xiaotai_camera_frame_t *frame)
{
    (void)self;
    assert(loans==1 && frame->data==buffer);
    --loans;
    ++returns;
    return 0;
}
static xiaotai_err_t close_camera(void *self)
{
    (void)self;
    assert(!loans && opens==closes+1);
    ++closes;
    return 0;
}
const xiaotai_camera_t *xiaotai_hal_camera(size_t index)
{
    static const xiaotai_camera_t camera={.set_power=power,.open=open_camera,.borrow=borrow,
        .release=give,.close=close_camera};
    return index?NULL:&camera;
}
static void wait_for(uint32_t generation,VisionMonitorState state)
{
    int64_t end=xiaotai_time_us()+6000000;
    for (;;) {
        VisionMonitorSnapshot v={0};
        if (xt_vision_read(generation,&v) && v.state==state) {
            if (state==VISION_ACTIVE)
                assert(v.flame_available && !v.fall_available && !v.flame_detected && v.frames);
            break;
        }
        assert(xiaotai_time_us()<end);
        xiaotai_delay_ms(10);
    }
}
int main(void)
{
    memset(buffer,128,sizeof(buffer));
    assert(!xt_vision_init());
    assert(xt_vision_begin(0));
    assert(!xt_vision_begin(20));
    wait_for(20,VISION_ACTIVE);
    xt_vision_end(19);
    assert(!xt_vision_idle());
    xt_vision_end(20);
    for (unsigned i=0;i<500 && !xt_vision_idle();++i) xiaotai_delay_ms(10);
    assert(xt_vision_idle() && opens==1 && closes==1 && !loans);
    assert(detector_calls==1);
    delayed=true;
    assert(!xt_vision_begin(22));
    wait_for(22,VISION_ACTIVE);
    assert(opens==2 && detector_calls==2);
    xt_vision_end(22);
    for (unsigned i=0;i<500 && !xt_vision_idle();++i) xiaotai_delay_ms(10);
    assert(xt_vision_idle() && opens==closes && !loans);
    unsigned seen=probes;
    assert(!xt_vision_begin(23));
    for (unsigned i=0;i<200 && probes==seen;++i) xiaotai_delay_ms(5);
    assert(probes>seen);
    xt_vision_end(23);
    for (unsigned i=0;i<100 && !xt_vision_idle();++i) xiaotai_delay_ms(5);
    assert(xt_vision_idle() && opens==3 && closes==3 && !loans && detector_calls==2);
    delayed=false;
    puts("vision: delayed first frame, model after release and cancellation before allocation passed");
    fail=true;
    assert(!xt_vision_begin(21));
    wait_for(21,VISION_ERROR);
    assert(!xt_vision_read(20,&(VisionMonitorSnapshot){0}));
    xt_vision_end(21);
    xt_vision_shutdown();
    VisionAlarm a={0};
    unsigned fire=VISION_ALARM_FIRE;
    assert(!vision_alarm_observe(&a,500,500,fire,fire));
    vision_alarm_arm(&a,1000);
    assert(!vision_alarm_observe(&a,1800,1000,fire,fire));
    uint64_t ticket=vision_alarm_observe(&a,2100,1990,fire,fire);
    assert(ticket && vision_alarm_can_dispatch(&a,ticket,2110,1990,fire,1990));
    assert(!vision_alarm_can_dispatch(&a,ticket,3110,1990,fire,1990));
    vision_alarm_finish(&a,ticket,VISION_ALARM_REQUESTED);
    assert(!vision_alarm_observe(&a,2400,2300,fire,fire));
    vision_alarm_disarm(&a);
    assert(!vision_alarm_can_continue(&a,ticket,2450));
    puts("vision: NV12 loan, inference fallback, preemption, alarm authorization and stale claims passed");
}
