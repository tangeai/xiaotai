// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct ppa_client_s *ppa_client_handle_t;

typedef struct { int reserved; } ppa_event_data_t;
typedef struct {
    bool (*on_trans_done)(ppa_client_handle_t, ppa_event_data_t *, void *);
} ppa_event_callbacks_t;

esp_err_t ppa_client_register_event_callbacks(ppa_client_handle_t client, const ppa_event_callbacks_t *cbs);
esp_err_t ppa_unregister_client(ppa_client_handle_t client);

typedef enum {
    PPA_OPERATION_SRM = 0,
    PPA_OPERATION_BLEND = 1,
    PPA_OPERATION_FILL = 2,
} ppa_operation_t;

typedef enum {
    PPA_DATA_BURST_LENGTH_8 = 8,
    PPA_DATA_BURST_LENGTH_16 = 16,
    PPA_DATA_BURST_LENGTH_32 = 32,
    PPA_DATA_BURST_LENGTH_64 = 64,
    PPA_DATA_BURST_LENGTH_128 = 128,
} ppa_data_burst_length_t;

typedef struct {
    ppa_operation_t oper_type;
    uint32_t max_pending_trans_num;
    ppa_data_burst_length_t data_burst_length;
    struct {
        uint32_t allow_pd : 1;
    } flags;
} ppa_client_config_t;

typedef enum {
    PPA_SRM_COLOR_MODE_RGB565 = 0,
} ppa_srm_color_mode_t;

typedef enum {
    PPA_FILL_COLOR_MODE_RGB565 = 0,
} ppa_fill_color_mode_t;

typedef enum {
    PPA_SRM_ROTATION_ANGLE_0 = 0,
    PPA_SRM_ROTATION_ANGLE_90 = 1,
    PPA_SRM_ROTATION_ANGLE_180 = 2,
    PPA_SRM_ROTATION_ANGLE_270 = 3,
} ppa_srm_rotation_angle_t;

typedef enum {
    PPA_ALPHA_NO_CHANGE = 0,
} ppa_alpha_update_mode_t;

typedef enum {
    PPA_TRANS_MODE_BLOCKING = 0,
    PPA_TRANS_MODE_NON_BLOCKING = 1,
} ppa_trans_mode_t;

typedef struct {
    struct {
        const void *buffer;
        uint32_t pic_w;
        uint32_t pic_h;
        uint32_t block_w;
        uint32_t block_h;
        uint32_t block_offset_x;
        uint32_t block_offset_y;
        ppa_srm_color_mode_t srm_cm;
    } in;
    struct {
        void *buffer;
        uint32_t buffer_size;
        uint32_t pic_w;
        uint32_t pic_h;
        uint32_t block_offset_x;
        uint32_t block_offset_y;
        ppa_srm_color_mode_t srm_cm;
    } out;
    ppa_srm_rotation_angle_t rotation_angle;
    float scale_x;
    float scale_y;
    bool mirror_x;
    bool mirror_y;
    bool rgb_swap;
    bool byte_swap;
    ppa_alpha_update_mode_t alpha_update_mode;
    ppa_trans_mode_t mode;
    void *user_data;
} ppa_srm_oper_config_t;

typedef struct {
    struct {
        void *buffer;
        uint32_t buffer_size;
        uint32_t pic_w;
        uint32_t pic_h;
        uint32_t block_offset_x;
        uint32_t block_offset_y;
        ppa_fill_color_mode_t fill_cm;
    } out;
    uint32_t fill_block_w;
    uint32_t fill_block_h;
    struct {
        uint8_t a;
        uint8_t r;
        uint8_t g;
        uint8_t b;
    } fill_argb_color;
    ppa_trans_mode_t mode;
    void *user_data;
} ppa_fill_oper_config_t;

esp_err_t ppa_register_client(const ppa_client_config_t *config, ppa_client_handle_t *ret_client);
esp_err_t ppa_do_scale_rotate_mirror(ppa_client_handle_t ppa_client, const ppa_srm_oper_config_t *config);
#ifdef XIAOTAI_PPA_MOCK_ONLY
const ppa_srm_oper_config_t *mock_last_srm(void);
unsigned mock_ppa_submits(void);
void mock_ppa_defer(void);
void mock_ppa_complete(void);
void mock_ppa_sync_fail(bool fail);
#endif
esp_err_t ppa_do_fill(ppa_client_handle_t ppa_client, const ppa_fill_oper_config_t *config);
