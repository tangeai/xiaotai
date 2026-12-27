// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>

typedef int liot_gpiolvl_e;
typedef int liot_gpioerr_e;
typedef void (*edge_fn)(void *);
typedef struct { edge_fn callback; void *arg; int signal; } liot_intcb_t;
typedef struct { int wakeup_pull, wakeup_edge; } liot_wakeup_cfg_t;
enum {
    L_GPIO_ERR_SUCCESS = 0, L_IO_LOW = 0, L_IO_HIGH = 1,
    L_WAKEUPAD_0, L_INT_EDGE_FALL, LIOT_FORCE_PULL_UP, L_PIN_FUNC_0,
    L_IO_INPUT, L_IO_OUTPUT, L_DOMAIN_ALL, L_VOLT_3_30V,
    L_GPIO_20 = 20, L_GPIO_22 = 22, L_GPIO_25 = 25,
};

int Liot_AonPowerCtl(bool);
int Liot_SetVoltage(int, int);
int Liot_SetPinFunc(int, int);
int Liot_GpioInit(int, int, int, liot_intcb_t *);
int Liot_GpioIntEnable(void);
int Liot_WakeupIntInit(int, liot_wakeup_cfg_t, edge_fn, void *);
int Liot_WakeupPadGetLevel(int);
int Liot_GpioGetLevel(int);
