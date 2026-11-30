/* XiaoTai bootstrap on Byle ACE86S (BR28 / uC-OS-II).
 *
 * late_initcall starts before the Byle app framework finishes bringing up the
 * Wi-Fi module, so the boot task waits for wifi_is_on() (bounded) before
 * starting the product runtime. */
#include "system/includes.h"
#include "app_config.h"
#include "init.h"
#include "os/os_api.h"
#include "byle_osal.h"
#include "xiaotai_app.h"
#include "xiaotai_console.h"
#include "xiaotai_metrics.h"
#include "xiaotai_ui.h"
#include "xiaotai_wake.h"
#include "wifi_connect.h"

#define XT_BOOT_TASK_STACK_WORDS (2048) /* 8 KiB */

static void xiaotai_osal_selftest(void)
{
    beken_mutex_t mutex = {0};
    beken_semaphore_t sem = {0};
    beken_queue_t queue = NULL;
    uint32_t item = 0x12345678U;
    uint32_t out = 0;
    int rc = 0;

    if (rtos_init_mutex(&mutex) == 0) {
        rc |= rtos_lock_mutex(&mutex);
        rc |= rtos_unlock_mutex(&mutex);
        (void)rtos_deinit_mutex(&mutex);
    } else {
        rc |= 1;
    }
    if (rtos_init_semaphore(&sem, 0) == 0) {
        rc |= rtos_set_semaphore(&sem);
        rc |= rtos_get_semaphore(&sem, 10);
        (void)rtos_deinit_semaphore(&sem);
    } else {
        rc |= 2;
    }
    if (rtos_init_queue(&queue, "xt_selftest", sizeof(uint32_t), 4) == 0) {
        rc |= rtos_push_to_queue(&queue, &item, 0);
        rc |= rtos_pop_from_queue(&queue, &out, 10);
        if (out != item) rc |= 4;
        (void)rtos_deinit_queue(&queue);
    } else {
        rc |= 8;
    }
    printf("[OSAL] t=%u selftest rc=%d %s\n", (unsigned)jiffies_msec(), rc,
           rc == 0 ? "PASS" : "FAIL");
}

static void xiaotai_boot_task(void *arg)
{
    (void)arg;
    printf("\n[XIAOTAI] t=%u boot board=%s headless=1 build=%s\n",
           (unsigned)jiffies_msec(), XIAOTAI_BOARD_ID,
           XIAOTAI_FIRMWARE_VERSION);
    printf("[XIAOTAI] bootstrap task running; awaiting platform adapters\n");
    xiaotai_osal_selftest();

    /* The Byle app framework initializes the Wi-Fi module in its own task.
     * `wifi_is_on()` is an empty shim in this SDK, so wait a bounded settle
     * instead of trusting it, then log the real module STA state. */
    os_time_dly(200); /* 2 s settle for module/peripheral initialization */
    printf("[XIAOTAI] sdk ready wifi_state=%d\n",
           (int)wifi_get_sta_connect_state());

    int rc = xiaotai_ui_init();
    if (rc != 0) {
        printf("[XIAOTAI] ui init rc=%d\n", rc);
    }
    (void)xiaotai_metrics_start();
    (void)xiaotai_console_start();
    xiaotai_wake_start();
    rc = xiaotai_app_start();
    printf("[XIAOTAI] app start rc=%d\n", rc);

    for (;;) {
        os_time_dly(600);
    }
}

static int xiaotai_bootstrap(void)
{
    int rc = os_task_create(xiaotai_boot_task, NULL, 5,
                            XT_BOOT_TASK_STACK_WORDS, 0, "xiaotai_boot");
    if (rc != 0) {
        printf("[XIAOTAI] boot task create failed rc=%d\n", rc);
        return rc;
    }
    return 0;
}

late_initcall(xiaotai_bootstrap);

/* The Byle SDK user_app still calls the removed TiRTC probe hook. Product
 * builds do not run probes, so provide an explicit no-op instead of linking
 * the experimental probe sources. */
void tirtc_probe_task_create(void)
{
    printf("[XIAOTAI] tirtc probe disabled (product build)\n");
}
