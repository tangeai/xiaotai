// SPDX-License-Identifier: MIT
#pragma once
/* The 3.0 basic application of the ESP-IDF boards (L6): what the boards share
 * of app_main. It starts the product (hardware abstraction, framework, desk
 * sample, identity and network engines, call, AI chat, intercom, signalling
 * bridge), runs the boot checks (parts, self-test, call and room media,
 * network, signalling, status screen) and then stays on the console as the
 * read-only AT field diagnostics. The product comes from the project's
 * generated/xiaotai_product_config.h (tools/generate_3_0_config.py); a board
 * project keeps its board table, its sdkconfig and these hooks. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One encoded video frame of the board (H.264 Annex-B access unit). */
typedef struct {
    const uint8_t *data;
    size_t size;
    bool key;
    uint32_t timestamp_ms;
} xiaotai_esp_app_video_frame_t;

typedef struct {
    /* The service list the HTTP check reads, read only; NULL or "": off. */
    const char *discovery_url;
    /* First of all, before the hardware abstraction (a boot contract). */
    void (*boot)(void);
    /* With the part checks, after the audio: the board's camera checks
     * (each through xiaotai_esp_app_part_check); the failed steps, which make
     * the camera part's state. NULL: the board has no camera. */
    unsigned (*camera_checks)(void);
    /* Once the network is up, before the HTTP check: failed steps. */
    unsigned (*net_up)(void);
    /* After the room media check: the board's own checks, printing their
     * results (xiaotai_esp_app_memory_mark after each). */
    void (*business_checks)(void);
    /* The board's video for a device video call (NULL: none): start powers
     * the camera and the encoder, next blocks for the next encoded frame
     * (a key frame when force_key; XIAOTAI_ERR_NOT_FOUND when none came in
     * time), done gives that frame back, stop releases everything. Called
     * from one task. */
    xiaotai_err_t (*video_start)(void);
    xiaotai_err_t (*video_next)(bool force_key, xiaotai_esp_app_video_frame_t *frame);
    void (*video_done)(void);
    void (*video_stop)(void);
} xiaotai_esp_app_board_t;

/* Use the generated capability selection, keeping only a board boot hook. */
void xiaotai_esp_app_start(const char *discovery_url, void (*boot)(void));

/* Runs the application on the calling task (app_main). It returns only when
 * the product cannot start; otherwise it stays on the console. NULL: no hooks. */
void xiaotai_esp_app_run(const xiaotai_esp_app_board_t *board);

/* True when the product needs every bit of need (xiaotai/needs.h). */
bool xiaotai_esp_app_needs(uint32_t need);
/* Runs check when the product needs it ("<name> check: n failures", a memory
 * mark after it); 0 when it does not. */
unsigned xiaotai_esp_app_part_check(const char *name, uint32_t need, unsigned (*check)(void));
/* Marks the end of a boot stage: internal RAM now and at its low point in the
 * stage, for the console and AT+MEM. */
void xiaotai_esp_app_memory_mark(const char *stage);

#ifdef __cplusplus
}
#endif
