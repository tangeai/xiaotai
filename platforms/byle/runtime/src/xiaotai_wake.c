/* Wake bridge on the ACE86S: reuse the Byle KWS engine as the wake sensor.
 *
 * Only the wake index is acted on; command words are ignored because XiaoTai
 * sends speech to its own AI service. On wake the KWS engine is stopped so the
 * ADC can be handed to the XiaoTai duplex audio path, then restarted when the
 * session owner returns to NONE. */
#include "xiaotai_wake.h"

#include "byle_compat.h"
#include "xiaotai_app.h"
#include "xiaotai_log.h"

#include <stdatomic.h>

#include "byle_kws_app.h"
#include "byle_kws_lib.h"
#include "os/os_api.h"

#define TAG "xiaotai_wake"

static atomic_bool s_started;
static atomic_bool s_paused;

static bool runtime_idle(void)
{
    xiaotai_runtime_t snapshot = {0};
    if (xiaotai_app_runtime_snapshot(&snapshot) != 0) return true;
    return snapshot.owner == XIAOTAI_OWNER_NONE;
}

static int kws_event_handler(int cmd_index, char *command)
{
    if (!atomic_load(&s_started)) return -1;
    bool wake_mode = byle_kws_mode_get() == ENGINE_MODE_WAKEUP;
    if (cmd_index != eCMD_wakeup_uni && !wake_mode) {
        /* Command words are not part of the XiaoTai product. */
        return -1;
    }
    if (!runtime_idle()) {
        BK_LOGI(TAG, "wake ignored: session busy\n");
        return -1;
    }
    BK_LOGI(TAG, "wake index=%d command=%s\n", cmd_index,
            command == NULL ? "" : command);
    (void)byle_kws_user_stop(KWS_WORK_IDLE);
    atomic_store(&s_paused, true);
    int rc = xiaotai_app_request_ai_start();
    if (rc != 0) {
        BK_LOGW(TAG, "ai start rejected rc=%d; resuming kws\n", rc);
        (void)byle_kws_user_start(ENGINE_KWS_MODE_WAKEUP);
        atomic_store(&s_paused, false);
    }
    return -1; /* stop handler chain */
}

static void wake_resume_task(void *argument)
{
    (void)argument;
    for (;;) {
        os_time_dly(20); /* 200 ms */
        if (atomic_load(&s_paused) && runtime_idle()) {
            int rc = byle_kws_user_start(ENGINE_KWS_MODE_WAKEUP);
            if (rc == 0) {
                atomic_store(&s_paused, false);
                BK_LOGI(TAG, "kws resumed\n");
            } else {
                BK_LOGW(TAG, "kws resume failed rc=%d\n", rc);
            }
        }
    }
}

void xiaotai_wake_start(void)
{
    if (atomic_exchange(&s_started, true)) return;
    int rc = kws_event_handler_register(kws_event_handler);
    if (rc != 0) {
        BK_LOGE(TAG, "kws handler register failed rc=%d\n", rc);
        atomic_store(&s_started, false);
        return;
    }
    rc = rtos_create_thread(NULL, 4, "xiaotai_wake", wake_resume_task, 2048, NULL);
    if (rc != 0) {
        BK_LOGE(TAG, "wake resume task failed rc=%d\n", rc);
    }
}

void xiaotai_wake_stop(void)
{
    atomic_store(&s_started, false);
    (void)kws_event_handler_unregister(kws_event_handler);
}
