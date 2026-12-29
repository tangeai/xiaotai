#pragma once
#include "liot_os.h"
#define LIOT_PWRUP_PANIC 0xe1
int liot_get_powerup_reason(uint8_t *);
