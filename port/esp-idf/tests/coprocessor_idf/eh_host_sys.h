// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
typedef int esp_err_t;
enum { ESP_OK = 0, ESP_FAIL = -1, ESP_ERR_INVALID_STATE = 0x103,
       ESP_ERR_NOT_FOUND = 0x105, ESP_ERR_TIMEOUT = 0x107 };
typedef struct { uint32_t major1, minor1, patch1; } eh_host_coprocessor_fwver_t;
typedef struct {
    char project_name[32], version[32], idf_ver[32];
    uint8_t app_elf_sha256[32];
} esp_hosted_app_desc_t;
esp_err_t eh_host_sys_get_cp_fw_version(eh_host_coprocessor_fwver_t *fw);
esp_err_t eh_host_sys_get_cp_app_desc(esp_hosted_app_desc_t *app);
