// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef enum {
    EF_NO_ERR = 0,
    EF_ERASE_ERR = 1,
    EF_READ_ERR = 2,
    EF_WRITE_ERR = 3,
    EF_ENV_NAME_ERR = 4,
    EF_ENV_NAME_EXIST = 5,
    EF_ENV_FULL = 6,
    EF_ENV_INIT_FAILED = 7,
} EfErrCode;

EfErrCode easyflash_init(void);
void ef_port_env_lock(void);
size_t ef_get_env_blob(const char *key, void *value_buf, size_t buf_len, size_t *saved_value_len);
EfErrCode ef_set_env_blob(const char *key, const void *value_buf, size_t buf_len);
EfErrCode ef_del_env(const char *key);
EfErrCode ef_save_env(void);
