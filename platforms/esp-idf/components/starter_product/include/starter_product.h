#ifndef STARTER_PRODUCT_H
#define STARTER_PRODUCT_H

/** @file starter_product.h AIROBOT S3 本地产品屏幕、触摸、设置与休眠控制。 */
#include <stdbool.h>
#include "esp_err.h"
#include "starter_voice.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 初始化 ST7789、FT6336/FT5x06 兼容触摸、LVGL 和产品 UI；重复调用安全。 */
esp_err_t starter_product_start(void);

/** The legacy touch-product controls are available after full UI startup. */
bool starter_product_full_ui_available(void);

/** Local console requests the same aquarium page through the LVGL task. */
esp_err_t starter_product_show_aquarium(void);

#ifdef CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM
/** Marks the local startup task's competing allocations and dispatch work. */
void starter_product_set_aquarium_bootstrap_busy(bool busy);
#else
static inline void starter_product_set_aquarium_bootstrap_busy(bool busy) { (void)busy; }
#endif

#if defined(CONFIG_STARTER_SCRIPT_APP) || defined(CONFIG_STARTER_LUA_APP)
bool starter_product_script_ready(void);
#ifndef CONFIG_STARTER_DUAL_SCRIPT_APP
esp_err_t starter_product_show_script(bool companion);
#endif
esp_err_t starter_product_script_status(bool reset_metrics);
esp_err_t starter_product_script_companion(bool enabled);
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
void starter_product_script_switch_status(void);
#endif
#endif

/** Credentials persisted: queue success feedback until platform startup finishes. */
void starter_product_binding_saved(void);

/**
 * 非阻塞投递已经识别出的本地语音意图；UI 与产品状态只在 LVGL 任务内修改。
 * 开发控制台和后续 WakeNet/MultiNet 适配器必须共用此入口。
 */
esp_err_t starter_product_submit_voice(const starter_voice_result_t *result);

#ifdef __cplusplus
}
#endif
#endif
