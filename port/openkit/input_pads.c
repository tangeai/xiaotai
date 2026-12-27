/*
 * SPDX-FileCopyrightText: 2025 Lierda Technology Co., Ltd.
 * SPDX-FileCopyrightText: 2026 Shenzhen Tange Intelligent Technology Co., Ltd. <https://tange.ai>
 * SPDX-License-Identifier: Apache-2.0
 */

/* V04 GPIO20/pin 5, GPIO22/pin 19 and wake pad 0. In polling mode the
 * display owns AON power and GPIO25. Only IRQ mode starts the rail here. */
#include "openkit_pads.h"
#include <stdbool.h>
#include <stddef.h>
#include "liot_gpio2.h"
#include "liot_log.h"
#include "liot_os.h"

int openkit_pads_listen(openkit_edge_fn gpio20, openkit_edge_fn gpio22,
                        openkit_edge_fn wake)
{
    liot_intcb_t key0_intcb = {
        .callback = gpio20,
        .arg = NULL,
        .signal = L_INT_EDGE_FALL,
    };
    liot_intcb_t key1_intcb = {
        .callback = gpio22,
        .arg = NULL,
        .signal = L_INT_EDGE_FALL,
    };
    liot_wakeup_cfg_t key2_cfg = {
        .wakeup_pull = LIOT_FORCE_PULL_UP,
        .wakeup_edge = L_INT_EDGE_FALL,
    };
    liot_gpioerr_e ret;

    ret = Liot_AonPowerCtl(true);
    if (ret != L_GPIO_ERR_SUCCESS)
    {
        return -1;
    }
    ret = Liot_SetVoltage(L_DOMAIN_ALL, L_VOLT_3_30V);
    if (ret != L_GPIO_ERR_SUCCESS)
    {
        return -2;
    }
    ret = Liot_GpioInit(L_GPIO_25, L_IO_OUTPUT, L_IO_HIGH, NULL);
    if (ret != L_GPIO_ERR_SUCCESS)
    {
        return -3;
    }

    ret = Liot_SetPinFunc(5, L_PIN_FUNC_0);
    if (ret != L_GPIO_ERR_SUCCESS)
    {
        return -4;
    }
    ret = Liot_SetPinFunc(19, L_PIN_FUNC_0);
    if (ret != L_GPIO_ERR_SUCCESS)
    {
        return -5;
    }

    ret = Liot_GpioInit(L_GPIO_20, L_IO_INPUT, L_IO_HIGH, &key0_intcb);
    if (ret != L_GPIO_ERR_SUCCESS)
    {
        return -6;
    }

    ret = Liot_GpioInit(L_GPIO_22, L_IO_INPUT, L_IO_HIGH, &key1_intcb);
    if (ret != L_GPIO_ERR_SUCCESS)
    {
        return -7;
    }

    ret = Liot_GpioIntEnable();
    if (ret != L_GPIO_ERR_SUCCESS)
    {
        return -8;
    }

    ret = Liot_WakeupIntInit(L_WAKEUPAD_0, key2_cfg, wake, NULL);
    if (ret != L_GPIO_ERR_SUCCESS)
    {
        return -9;
    }
    return 0;
}

uint32_t openkit_pads_tick(void)
{
    return liot_rtos_get_system_tick();
}

static void wake_event(void *arg) { (void)arg; }

int openkit_wake_open(void)
{
    const liot_wakeup_cfg_t config = {
        .wakeup_pull = LIOT_FORCE_PULL_UP, .wakeup_edge = L_INT_EDGE_FALL
    };
    int rc = Liot_WakeupIntInit(L_WAKEUPAD_0, config, wake_event, NULL);
    if (rc) liot_trace("[KEY] wakeup pad init failed ret=%d\r\n", rc);
    return rc;
}

int openkit_wake_read(void)
{
    liot_gpiolvl_e level = Liot_WakeupPadGetLevel(L_WAKEUPAD_0);
    return level == L_IO_LOW ? 1 : level == L_IO_HIGH ? 0 : -1;
}

int openkit_pads_open(void)
{
    liot_gpioerr_e rc;
    int stage = 1;
    rc = Liot_SetPinFunc(5, L_PIN_FUNC_0);
    if (rc) goto fail;
    stage = 2;
    rc = Liot_SetPinFunc(19, L_PIN_FUNC_0);
    if (rc) goto fail;
    stage = 3;
    rc = Liot_GpioInit(L_GPIO_20, L_IO_INPUT, L_IO_HIGH, NULL);
    if (rc) goto fail;
    stage = 4;
    rc = Liot_GpioInit(L_GPIO_22, L_IO_INPUT, L_IO_HIGH, NULL);
    if (rc) goto fail;
    return 0;
fail:
    liot_trace("[KEY] init failed stage=%d ret=%d\r\n", stage, rc);
    return -stage;
}

int openkit_pads_read(void)
{
    liot_gpiolvl_e left = Liot_GpioGetLevel(L_GPIO_20);
    liot_gpiolvl_e right = Liot_GpioGetLevel(L_GPIO_22);
    if ((left != L_IO_LOW && left != L_IO_HIGH) ||
        (right != L_IO_LOW && right != L_IO_HIGH)) return -1;
    return (left == L_IO_LOW ? 1 : 0) | (right == L_IO_LOW ? 2 : 0);
}
