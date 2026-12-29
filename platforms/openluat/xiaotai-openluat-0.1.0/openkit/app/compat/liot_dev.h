#pragma once
#include "liot_os.h"
#define LIOT_DEV_SUCCESS 0
int liot_dev_get_imei(char *dst,size_t n,int sim);
int liot_dev_get_firmware_version(char *dst,size_t n);
