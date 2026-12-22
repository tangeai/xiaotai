/* XiaoTai bootstrap on Byle ACE86S (BR28 / uC-OS-II).
 *
 * The Byle app framework owns the Wi-Fi transport. Its netTask is created
 * after the SDK starts the transport. */
#include "system/includes.h"
#include "app_config.h"
#include "asm/power/power_reset.h"
#include "init.h"
#include "os/os_api.h"
#include "system/boot.h"
#include "byle_osal.h"
#include "byle_thread.h"
#include "xiaotai_app.h"
#include "xiaotai_console.h"
#include "xiaotai_metrics.h"
#include "xiaotai_ui.h"
#include "xiaotai_wake.h"
#include "xiaotai_build_identity.h"
#include "xiaotai_quiet_log.h"

#if HARDWARE_BOARD_BYTE != ACE86SV02 || BYLE_ADC_MIC_CHA != AUDIO_ADC_MIC_0 || \
    D306_EN || MUTE_PORT != IO_PORTG_00 || MUTE_TYPE != LOW_MUTE
#error "ACE86S baseboard V3 audio profile mismatch; apply third_party/tools/apply_byle_patches.py"
#endif

#define XT_BOOT_TASK_STACK_WORDS (2048) /* 8 KiB */
#define XT_WIFI_WAIT_MS 5000U
#define XT_WIFI_SETTLE_TICKS 100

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
#if XIAOTAI_QUIET_LOG
    xiaotai_quiet_boot_identity();
#endif
    printf("\n[XIAOTAI] t=%u boot board=%s headless=1 build=%s\n",
           (unsigned)jiffies_msec(), XIAOTAI_BOARD_ID,
           XIAOTAI_BUILD_VERSION);
    printf("[XBOOT] image=boot-diagnostic git=%s build=%u\n",
           XIAOTAI_BUILD_ID, (unsigned)XIAOTAI_BUILD_NUMBER);
    printf("[XBOOT] audio board=ACE86SV02 mic=ADC_MIC_0 d306=%u pa_mute=PG00 active=low system_volume=%u tone_volume=%u\n",
           (unsigned)D306_EN, (unsigned)POWER_ON_DEFAULT_VOL,
           (unsigned)TOOL_TONE_MODE_DEFAULE_VOLUME);
    printf("[XBOOT] VM start=0x%08x bytes=0x%08x\n",
           (unsigned)boot_info.vm.vm_saddr, (unsigned)boot_info.vm.vm_size);
    /* Bit positions are the SDK's enum RST_REASON values. */
    unsigned reset_flags = 0;
    for (unsigned reason = MSYS_P11_RST; reason <= P33_LPTMR_TIMEOUT_RST; ++reason) {
        if (is_reset_source((enum RST_REASON)reason)) {
            reset_flags |= 1U << reason;
        }
    }
    printf("[XBOOT] reset flags=%08x exception=%u assert=%u watchdog=%u\n",
           reset_flags, (reset_flags >> P33_EXCEPTION_SOFT_RST) & 1U,
           (reset_flags >> P33_ASSERT_SOFT_RST) & 1U,
           (reset_flags >> P11_WDT_RST) & 1U);
    printf("[XBOOT] osal begin\n");
    xiaotai_osal_selftest();

    /* The SDK declares wifi_is_on(), but its implementation has no return. */
    const unsigned wait_start = (unsigned)jiffies_msec();
    printf("[XBOOT] sdk netTask wait begin timeout_ms=%u\n", XT_WIFI_WAIT_MS);
    while ((unsigned)jiffies_msec() - wait_start < XT_WIFI_WAIT_MS &&
           os_task_get_handle("netTask") == NULL) {
        os_time_dly(1);
    }
    if (os_task_get_handle("netTask") == NULL) {
        printf("[XBOOT] sdk netTask timeout; waiting to start product\n");
        while (os_task_get_handle("netTask") == NULL) {
            os_time_dly(XT_WIFI_SETTLE_TICKS);
        }
    }
    printf("[XBOOT] sdk netTask found elapsed_ms=%u\n",
           (unsigned)jiffies_msec() - wait_start);
    os_time_dly(XT_WIFI_SETTLE_TICKS);
    printf("[XIAOTAI] sdk ready netTask=1\n");

    printf("[XBOOT] ui begin\n");
    int rc = xiaotai_ui_init();
    printf("[XBOOT] ui rc=%d; metrics begin\n", rc);
    rc = xiaotai_metrics_start();
    printf("[XBOOT] metrics rc=%d; console begin\n", rc);
    rc = xiaotai_console_start();
    printf("[XBOOT] console rc=%d; wake begin\n", rc);
    xiaotai_wake_start();
    printf("[XBOOT] wake done; app begin\n");
    rc = xiaotai_app_start();
    printf("[XIAOTAI] app start rc=%d\n", rc);

    printf("[XBOOT] releasing boot task stack\n");
    os_task_kill_self("xiaotai_boot");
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
