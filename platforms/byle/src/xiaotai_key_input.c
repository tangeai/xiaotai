#include "xiaotai_button.h"
#include "board_button.h"
#include "byle_compat.h"
#include "xiaotai_key_gesture.h"
#include <os/os.h>
#include "xiaotai_log.h"
#ifdef XIAOTAI_203D1
#include "xiaotai_handoff202.h"
#endif
#define TAG "xiaotai_keys"
static beken_thread_t thread;
static xiaotai_button_event_fn callback;
static void *context;
static void key_task(beken_thread_arg_t arg)
{
    (void)arg;
    /* Drop all input during startup; first real sample still disarms a held
     * key until release using the existing gesture implementation. */
    rtos_delay_milliseconds(3000);
    xiaotai_key_gesture_t keys[3] = {0};
    for (;;) {
        uint32_t now = rtos_get_time();
        for (unsigned i=0; i<3; ++i) {
            bool released=xiaotai_board_key_released(i);
            if (!keys[i].initialized || released!=keys[i].candidate)
                BK_LOGD(TAG,"key input index=%u released=%u at-ms=%u\n",i,(unsigned)released,(unsigned)now);
#ifdef XIAOTAI_203D1
            bool was_down=keys[i].initialized && !keys[i].stable;
#endif
            xiaotai_key_event_t e = i==0?xiaotai_key_sample(&keys[i],released,now):
                xiaotai_key_sample_single(&keys[i],released,now);
#ifdef XIAOTAI_203D1
            if (i==0 && was_down!=(!keys[i].stable))
                X202("key_edge",!keys[i].stable,e);
#endif
            if (e!=XIAOTAI_KEY_NONE)
                BK_LOGI(TAG,"key gesture index=%u event=%u at-ms=%u\n",i,(unsigned)e,(unsigned)now);
            if (i==0 && e==XIAOTAI_KEY_SHORT) callback(XIAOTAI_BUTTON_SHORT, context);
            else if (i==0 && e==XIAOTAI_KEY_DOUBLE) callback(XIAOTAI_BUTTON_DOUBLE, context);
            else if (i==1 && e==XIAOTAI_KEY_SHORT) callback(XIAOTAI_BUTTON_VOLUME_UP, context);
            else if (i==2 && e==XIAOTAI_KEY_SHORT) callback(XIAOTAI_BUTTON_VOLUME_DOWN, context);
            else if (i==1 && e==XIAOTAI_KEY_LONG) callback(XIAOTAI_BUTTON_PROVISION, context);
        }
#ifdef XIAOTAI_203D1
        /* Three stable samples per edge. One BR28 tick catches shorter
         * releases without changing the common double/long deadlines. */
        rtos_delay_milliseconds(10);
#else
        rtos_delay_milliseconds(20);
#endif
    }
}
int xiaotai_button_start(xiaotai_button_event_fn cb, void *ctx)
{
    if (!cb) return BK_ERR_PARAM;
    if (thread) return BK_ERR_BUSY;
    int rc=xiaotai_board_button_init();
    if (rc!=BK_OK) return rc;
    BK_LOGI(TAG,"key inputs main/PB1=%u S1/unmapped=%u S3/unmapped=%u (1=released); guard=3000ms\n",
            (unsigned)xiaotai_board_key_released(0),(unsigned)xiaotai_board_key_released(1),
            (unsigned)xiaotai_board_key_released(2));
    callback=cb; context=ctx;
    return rtos_create_thread(&thread,4,"xiaotai_keys",key_task,2048, NULL);
}
