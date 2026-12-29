#pragma once
#include <stddef.h>
int liot_nvm_fread(const char *,void *,size_t,size_t);
int liot_nvm_fwrite(const char *,const void *,size_t,size_t);
