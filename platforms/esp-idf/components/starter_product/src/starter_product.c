#include "xiaotai_binding_countdown.h"
/*
 * AIROBOT S3 产品界面。
 *
 * 320x240 横屏提供语音 AI、设备语音与微信语音入口。
 * LVGL 回调只写本地状态或投递 runtime 意图；网络与 TiRTC 状态仍由各自任务
 * 持有。屏幕休眠使用单调时间，触摸和持续声音活动均可唤醒。
 */
#include "starter_product.h"
#if defined(CONFIG_STARTER_SCRIPT_APP) || defined(CONFIG_STARTER_LUA_APP)
#include "starter_script_app.h"
#ifdef CONFIG_STARTER_AQUARIUM_LUA_ONLY
#include "starter_aquarium_save.h"
#endif
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
#include "xiaotai_script_host.h"
#endif
#endif
#include "xiaotai_ui_copy.h"
#include "xiaotai_verification_code.h"
#include "icon_small.h"
#if CONFIG_IDF_TARGET_ESP32P4
#include "icon_big.h"
#endif

#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
#include "esp_random.h"
#endif
#include "esp_lvgl_port.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "nvs.h"
#include "platform_client.h"
#include "runtime_config.h"
#include "config_store.h"
#include "starter_media.h"
#include "starter_runtime.h"
#include "starter_ota.h"
#include "starter_recognition.h"
#ifndef XIAOTAI_RECOGNITION_HOME_SWITCH
#define XIAOTAI_RECOGNITION_HOME_SWITCH 0
#endif
#include "wifi_manager.h"
#if CONFIG_IDF_TARGET_ESP32P4
#include "display_driver.h"
#include "p4_video.h"
#include "bsp/display.h"
#else
#include "board_config.h"
#if BOARD_HAS_COLOR_LCD
#include "board_display.h"
#endif
#include "starter_s3_display.h"
#include "xiaotai_board_text_display.h"
#endif

#if XIAOTAI_PRODUCT_FONT_SIZE == 0
#define XIAOTAI_PRODUCT_FONT (*LV_FONT_DEFAULT)
#elif XIAOTAI_PRODUCT_FONT_SIZE == 24
LV_FONT_DECLARE(ui_font_cn_24);
#define XIAOTAI_PRODUCT_FONT ui_font_cn_24
#elif XIAOTAI_PRODUCT_FONT_SIZE == 16
LV_FONT_DECLARE(ui_font_cn_16);
#define XIAOTAI_PRODUCT_FONT ui_font_cn_16
#else
#error "Select a supported product font size"
#endif

#if CONFIG_IDF_TARGET_ESP32P4
#define LCD_H_RES 480
#define LCD_V_RES 320
#endif

#define PRODUCT_NVS "product"
#define PRODUCT_HINT_FIRST_MS 600
#define PRODUCT_HINT_PERIOD_MS 12000
#define PRODUCT_HINT_VISIBLE_MS 3200
#define PRODUCT_AMBIENT_VISIBLE_MS 4500
#define PRODUCT_IDLE_DAYDREAM_MS 45000
#define PRODUCT_IDLE_SLEEPY_MS 180000
#define PRODUCT_VOICE_FEEDBACK_MS 3200
#define PRODUCT_WIFI_CONNECTED_TEXT "Wi-Fi 连接成功"
#define PRODUCT_WIFI_FAILED_TEXT "Wi-Fi 连接失败，请重新配网"
#define PRODUCT_REST_AUDIO_GUARD_MS 2500
#define PRODUCT_VOICE_QUEUE_LENGTH 8
#define WAV_PCM_OFFSET 44U
/* Audio/AEC tasks run at priority 7/8, strictly above LVGL priority 6, so an
 * unpinned LVGL task (-1 / tskNO_AFFINITY) on hybrid aquarium builds avoids
 * 60-160 ms starvation on CPU0 during Wi-Fi/LwIP/TiRTC bursts without stealing
 * audio deadlines. Non-hybrid boards keep CPU0 affinity. */
#define PRODUCT_UI_TASK_PRIORITY 6
#ifdef CONFIG_STARTER_SCRIPT_HYBRID_AQUARIUM
#define PRODUCT_UI_TASK_CORE (-1)
#else
#define PRODUCT_UI_TASK_CORE 0
#endif
#define PRODUCT_UI_TASK_STACK_BYTES (16 * 1024)
#define PRODUCT_VIDEO_TICK_MS 30U
#define PRODUCT_UI_REFRESH_SLOW_US (20LL * 1000LL)
#define PRODUCT_UI_REFRESH_LOG_INTERVAL_US (5LL * 1000LL * 1000LL)
#define PRODUCT_CALL_ROTATE_SIZE_PX 48
#define PRODUCT_CALL_ROTATE_RIGHT_PX 16
#define PRODUCT_CALL_ROTATE_TOP_PX 64
#define PRODUCT_CALL_ROTATION_HINT_MS 1200
#define FACE_CANVAS_W 220
#define FACE_CANVAS_H 108
#define QR_CANVAS_SIZE 136
#define HOME_BACKGROUND_COLOR 0x07151C
#define CONTACTS_PER_PAGE 3U

extern const uint8_t kids_watch_outgoing_tiny_wav_start[]
    asm("_binary_kids_watch_outgoing_tiny_wav_start");
extern const uint8_t kids_watch_outgoing_tiny_wav_end[]
    asm("_binary_kids_watch_outgoing_tiny_wav_end");
extern const uint8_t kids_watch_incoming_tiny_wav_start[]
    asm("_binary_kids_watch_incoming_tiny_wav_start");
extern const uint8_t kids_watch_incoming_tiny_wav_end[]
    asm("_binary_kids_watch_incoming_tiny_wav_end");
extern const uint8_t ai_ack_female_8k_wav_start[]
    asm("_binary_ai_ack_female_8k_wav_start");
extern const uint8_t ai_ack_female_8k_wav_end[]
    asm("_binary_ai_ack_female_8k_wav_end");
extern const uint8_t ai_ack_male_8k_wav_start[]
    asm("_binary_ai_ack_male_8k_wav_start");
extern const uint8_t ai_ack_male_8k_wav_end[]
    asm("_binary_ai_ack_male_8k_wav_end");

typedef enum {
    PAGE_HOME_FACE = 0,
    PAGE_HOME_CLOCK,
    PAGE_AI_CHAT,
    PAGE_MENU,
    PAGE_CONTACTS,
    PAGE_CONTACT_DETAIL,
    PAGE_EMOJIS,
    PAGE_EMOJI_PREVIEW,
    PAGE_SETTINGS,
    PAGE_RESET_CONFIRM,
    PAGE_NETWORK,
    PAGE_BINDING,
    PAGE_CALL,
    PAGE_CALL_RESULT,
    PAGE_DIAGNOSTICS,
    PAGE_WECHAT_QR,
    PAGE_ROOM,
    PAGE_ROOM_CODE,
    PAGE_ROOM_PASSWORD,
    PAGE_ROOM_LEAVE_CONFIRM,
#if defined(CONFIG_STARTER_SCRIPT_APP) || defined(CONFIG_STARTER_LUA_APP)
    PAGE_SCRIPT,
#endif
#ifdef CONFIG_STARTER_AQUARIUM
    PAGE_AQUARIUM,
#endif
} product_page_t;

typedef enum {
    ACTION_AI = 1,
    ACTION_MENU,
    ACTION_HOME,
    ACTION_CONTACTS,
    ACTION_EMOJIS,
    ACTION_SETTINGS,
    ACTION_NETWORK,
    ACTION_VOLUME_DOWN,
    ACTION_VOLUME_UP,
    ACTION_SPEAKER_MUTE,
    ACTION_MIC_MUTE,
    ACTION_MIC_SENSITIVITY_DOWN,
    ACTION_MIC_SENSITIVITY_UP,
    ACTION_SLEEP,
    ACTION_ACK_VOICE,
    ACTION_FACTORY_RESET,
    ACTION_FACTORY_RESET_CANCEL,
    ACTION_FACTORY_RESET_CONFIRM,
    ACTION_EMOJI_APPLY,
    ACTION_NETWORK_BACK,
    ACTION_CALL_ACCEPT,
    ACTION_CALL_REJECT,
    ACTION_CALL_HANGUP,
    ACTION_CALL_MUTE,
    ACTION_CALL_CAMERA,
    ACTION_CALL_ROTATE,
    ACTION_AI_BACK,
    ACTION_CONTACTS_BACK,
    ACTION_CONTACTS_PREVIOUS,
    ACTION_CONTACTS_NEXT,
    ACTION_VOICE_CALL,
    ACTION_VIDEO_CALL,
    ACTION_DIAGNOSTICS,
    ACTION_DIAG_SYSTEM,
    ACTION_DIAG_AUDIO,
    ACTION_DIAG_EVENTS,
    ACTION_WECHAT_QUICK,
    ACTION_ROOM,
    ACTION_ROOM_CREATE,
    ACTION_ROOM_CREATE_PASSWORD,
    ACTION_ROOM_JOIN,
    ACTION_ROOM_LEAVE,
    ACTION_ROOM_INPUT_DELETE,
    ACTION_ROOM_INPUT_SUBMIT,
    ACTION_ROOM_INPUT_SKIP,
    ACTION_PREFERENCES_RETRY,
    ACTION_ROOM_LEAVE_CONFIRM = 60,
    ACTION_ROOM_LEAVE_CANCEL,
    ACTION_ROOM_PREVIOUS,
    ACTION_ROOM_NEXT,
    ACTION_ROOM_DIGIT_BASE = 80,
#ifdef CONFIG_STARTER_AQUARIUM
    ACTION_AQUARIUM=90, ACTION_AQUARIUM_CLOSE, ACTION_AQUARIUM_VISIT,
    ACTION_AQUARIUM_ACCEPT, ACTION_AQUARIUM_REJECT, ACTION_AQUARIUM_RETURN,
    ACTION_AQUARIUM_MIC, ACTION_AQUARIUM_FEED,
#endif
    ACTION_CONTACT_BASE = 100,
    ACTION_CONTACT_CALL_BASE = 120,
    ACTION_EMOJI_BASE = 200,
} product_action_t;

/* Numeric keypad actions must never alias navigation or editing actions. */
_Static_assert(ACTION_ROOM_INPUT_SKIP < ACTION_ROOM_LEAVE_CONFIRM,
               "room controls overlap confirmation actions");
_Static_assert(ACTION_ROOM_NEXT < ACTION_ROOM_DIGIT_BASE,
               "room controls overlap keypad actions");
_Static_assert(ACTION_ROOM_DIGIT_BASE + 10 <= ACTION_CONTACT_BASE,
               "room keypad overlaps contact actions");

typedef struct {
    uint8_t volume;
    bool speaker_muted;
    bool microphone_muted;
    uint8_t microphone_sensitivity;
    bool acknowledgement_male;
    uint8_t sleep_index;
    uint8_t emoji_index;
} product_preferences_t;

static const char *TAG = "starter_product";
static bool s_started;
static QueueHandle_t s_voice_queue;
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
typedef enum { SCRIPT_UI_NATIVE, SCRIPT_UI_COMPANION, SCRIPT_UI_AQUARIUM, SCRIPT_UI_METRICS } script_ui_action_t;
typedef struct {
    int64_t submitted_us;
    uint32_t generation, page_epoch, session_generation;
    script_ui_action_t action;
} script_ui_request_t;
typedef struct {
    bool script;
    union {
        starter_voice_result_t voice;
        script_ui_request_t request;
    };
} product_ui_event_t;
#endif
#if !CONFIG_IDF_TARGET_ESP32P4
#if BOARD_HAS_COLOR_LCD
static esp_lcd_panel_io_handle_t s_lcd_io;
static esp_lcd_panel_handle_t s_lcd_panel;
static szpi_board_display_t s_board_display;
static esp_lcd_touch_handle_t s_touch;
static lv_indev_t *s_lvgl_touch;
#endif
static _Atomic starter_s3_display_mode_t s_display_mode;
static const xiaotai_board_text_display_t *s_text_display;
#endif
static lv_disp_t *s_display;
static product_page_t s_page = PAGE_HOME_FACE;
static bool s_room_ui_active;
static uint8_t s_room_members_page;
static lv_obj_t *s_room_code_label;
static lv_obj_t *s_room_online_label;
static lv_obj_t *s_room_status_label;
static lv_obj_t *s_room_input_feedback_label;
static lv_obj_t *s_room_members_caption;
static lv_obj_t *s_room_member_labels[3];
static lv_obj_t *s_room_member_status_labels[3];
static char s_room_member_text[3][sizeof(((starter_room_member_t *)0)->id)];
static lv_obj_t *s_room_page_label;
static lv_obj_t *s_room_previous_button;
static lv_obj_t *s_room_next_button;
static lv_obj_t *s_room_ptt_button;
static lv_obj_t *s_room_connecting_label;
static product_page_t s_call_return_page = PAGE_HOME_FACE;
static product_preferences_t s_preferences = {
    .volume = 7, .microphone_sensitivity = 4, .sleep_index = 1,
};
static int64_t s_last_interaction_ms;
static int64_t s_hint_due_ms;
static int64_t s_hint_hide_ms;
static int64_t s_ambient_hide_ms;
static int64_t s_last_gesture_ms;
typedef enum {
    CALL_RING_NONE = 0,
    CALL_RING_OUTGOING,
    CALL_RING_INCOMING,
    /* One-shot local acknowledgement before the remote AI session is ready. */
    CALL_RING_AI_ACK,
} call_ring_kind_t;
typedef enum {
    WIFI_NOTICE_NONE = 0,
    WIFI_NOTICE_CONNECTED,
    WIFI_NOTICE_FAILED,
} wifi_notice_t;
static atomic_uint s_call_ring_kind;
#if !CONFIG_IDF_TARGET_ESP32P4
static atomic_bool s_reduced_feedback_tone;
#endif
typedef struct {
    int64_t expires_ms;
    bool male;
    uint32_t expected_session;
    uint32_t playback_epoch;
    uint32_t wake_token;
} ai_ack_t;
static QueueHandle_t s_ai_ack_queue;
static ai_ack_t s_pending_ai_ack; /* UI task only; queue publishes to audio task */
static lv_obj_t *s_wake_debug_label; /* Top-layer object: survives page replacement. */
static int64_t s_wake_debug_hide_ms;
static uint32_t s_wake_debug_session;
static uint32_t s_previous_ai_generation;
static TaskHandle_t s_call_ring_task;
static int64_t s_call_result_hide_ms;
#if CONFIG_IDF_TARGET_ESP32P4
static int64_t s_call_rotation_hint_hide_ms;
static uint16_t s_call_rotation_hint;
#endif
static uint32_t s_wifi_signal_revision = UINT32_MAX;
static int s_wifi_signal_style = -1;
static bool s_previous_wifi_connected;
static bool s_previous_wifi_failed;
static wifi_notice_t s_pending_wifi_notice;
static wifi_notice_t s_wifi_notice;
static int64_t s_voice_feedback_hide_ms;
static int64_t s_audio_wake_guard_until_ms;
static bool s_display_awake = true;
static bool s_hint_visible;
static bool s_ambient_visible;
static uint8_t s_previous_audio_level;
static uint8_t s_expression_audio_level;
static starter_playback_waveform_t s_playback_waveform;
static bool s_rendered_waveform;
static bool s_face_tag_active;
static bool s_face_default_ai;
static bool s_rendered_default_ai;
static bool s_prefer_local_expression = true;
static uint8_t s_idle_persona_stage = UINT8_MAX;
static starter_runtime_state_t s_previous_runtime_state = STARTER_RUNTIME_WAITING;
static bool s_previous_call_microphone_muted;
#if CONFIG_IDF_TARGET_ESP32P4
static bool s_previous_call_camera_enabled;
#endif
static bool s_previous_call_incoming;
static starter_ai_ui_phase_t s_previous_ai_phase = STARTER_AI_UI_IDLE;
static char s_previous_subtitle[193];
static char s_rendered_expression[16];
static char s_last_history_subtitle[193];
/* Board opt-in for task-only caption payloads. Keep UI state, locks, DMA and
 * Flash/NVS stacks in their existing memory. Static BSS preserves capacity,
 * boot-time zeroing and lifetime without a new allocation/failure path. */
#if XIAOTAI_UI_TEXT_PSRAM
#if !CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY
#error "XIAOTAI_UI_TEXT_PSRAM requires external BSS"
#endif
#define PRODUCT_CAPTION_BSS_ATTR EXT_RAM_BSS_ATTR
#else
#define PRODUCT_CAPTION_BSS_ATTR
#endif
static PRODUCT_CAPTION_BSS_ATTR char s_ai_history[2048];
static PRODUCT_CAPTION_BSS_ATTR char s_ai_display[2304];
#undef PRODUCT_CAPTION_BSS_ATTR
static char s_call_result[33];
static char s_previous_verification_code[17];
static lv_obj_t *s_binding_countdown_label;
static unsigned s_binding_displayed_seconds;
static char s_voice_feedback[65];
static uint8_t s_selected_contact;
static starter_product_contact_t s_displayed_contacts[STARTER_PRODUCT_CONTACTS_MAX];
static uint8_t s_displayed_contact_count;
static starter_product_contact_t s_selected_target;
static uint8_t s_contacts_page;
static uint8_t s_preview_emoji;
static product_page_t s_network_back_page = PAGE_MENU;
static uint8_t s_previous_contact_count;
static starter_product_contact_t s_previous_contacts[STARTER_PRODUCT_CONTACTS_MAX];
static bool s_wechat_qr_rendered_checked;
static uint32_t s_contact_guide_sequence;
static starter_room_ui_phase_t s_previous_room_phase;
static bool s_previous_room_ptt;
static uint8_t s_previous_room_online_count;
static char s_previous_room_code[7];
static char s_previous_room_message[49];
static int64_t s_ui_refresh_slow_last_us;
static char s_room_input[7];
static bool s_room_input_create;
static char s_room_join_code[7];
typedef enum {
    FACTORY_RESET_IDLE = 0,
    FACTORY_RESET_RUNNING,
    FACTORY_RESET_FAILED,
} factory_reset_status_t;
static atomic_int s_factory_reset_status;
static atomic_bool s_factory_reset_requested;
static factory_reset_status_t s_rendered_factory_reset_status = FACTORY_RESET_IDLE;

/* 当前页面对象只在 LVGL 任务内创建和访问。 */
static lv_obj_t *s_clock;
static lv_obj_t *s_wifi_signal;
static bool s_header_has_back;
static lv_obj_t *s_wifi_signal_bars[4];
#if !defined(CONFIG_TIRTC_NETWORK_4G)
#define CONFIG_TIRTC_NETWORK_4G 0
#endif
static lv_obj_t *s_date;
static lv_obj_t *s_state;
static lv_obj_t *s_subtitle;
static lv_obj_t *s_recognition_label;
static lv_obj_t *s_recognition_result;
static lv_obj_t *s_recognition_icon;
static lv_obj_t *s_recognition_cooldown_fill;
static lv_obj_t *s_recognition_ai_text;
static lv_obj_t *s_recognition_icon_parts[16];
static size_t s_recognition_icon_part_count;
static char s_previous_recognition[1728];
static char s_previous_recognition_status[128];
static int64_t s_recognition_status_until_ms;
static bool s_recognition_status_visible;
static char s_last_scrolled_result[1536];
static bool s_recognition_result_finished = true;
static lv_obj_t *s_hint;
static lv_obj_t *s_activity;
static lv_obj_t *s_face;
/* One persistent RGB565 scene is deliberately used for a face.  Independent
 * LVGL objects had valid geometry but their separate dirty rectangles could be
 * dropped by this panel's flush path.  A canvas gives the display one atomic
 * face region to commit, matching the image-asset pattern in device-monitor. */
static lv_color_t *s_face_canvas_buffer;
static lv_color_t *s_qr_canvas_buffer;
static lv_obj_t *s_ai_history_label;
static lv_obj_t *s_ai_history_panel;
static lv_obj_t *s_header_title;
static lv_obj_t *s_call_peer_label;
static lv_obj_t *s_call_status_label;
static lv_obj_t *s_call_accept_button;
static lv_obj_t *s_call_reject_button;
static lv_obj_t *s_call_mute_button;
#if CONFIG_IDF_TARGET_ESP32P4
static lv_obj_t *s_call_camera_button;
static lv_obj_t *s_call_rotate_button;
static lv_obj_t *s_call_rotation_hint_label;
#endif
static lv_obj_t *s_call_hangup_button;
/* Settings owns a small persistent set of labels.  These pointers are only
 * dereferenced from the LVGL task and are cleared before a page is rebuilt. */
static lv_obj_t *s_settings_volume;
static lv_obj_t *s_settings_speaker;
static lv_obj_t *s_settings_microphone;
static lv_obj_t *s_settings_microphone_sensitivity;
static lv_obj_t *s_settings_sleep;
static lv_obj_t *s_settings_acknowledgement;
static lv_obj_t *s_factory_reset_status_label;

static const uint16_t s_sleep_minutes[] = {1, 5, 10, 30, 0};
static const char *const s_sleep_names[] = {
    "1 分钟", "5 分钟", "10 分钟", "30 分钟", "永不",
};
static const char *const s_emoji_names[] = {
    "中性", "开心", "大笑", "逗趣", "难过", "生气", "哭泣",
    "喜爱", "害羞", "惊讶", "震惊", "思考", "眨眼", "酷",
    "放松", "美味", "亲亲", "自信", "困倦", "搞怪", "困惑",
};
static const char *const s_emoji_keys[] = {
    "neutral", "happy", "laughing", "funny", "sad", "angry", "crying",
    "loving", "embarrassed", "surprised", "shocked", "thinking",
    "winking", "cool", "relaxed", "delicious", "kissy", "confident",
    "sleepy", "silly", "confused",
};

static int64_t monotonic_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void backlight_set(bool awake)
{
#if CONFIG_IDF_TARGET_ESP32P4
    (void)bsp_display_brightness_set(awake ? 100 : 0);
#else
    if (s_display_mode != S3_DISPLAY_FULL && s_display_mode != S3_DISPLAY_LIGHT) return;
#if BOARD_HAS_COLOR_LCD
    (void)szpi_board_display_set_awake(awake);
#endif
#endif
    s_display_awake = awake;
}

static void note_interaction(void)
{
    s_last_interaction_ms = monotonic_ms();
    if (!s_display_awake) {
        backlight_set(true);
    }
}

/* PREFERENCE_SAVE_STATE */
typedef enum {
    PREFERENCES_IDLE, PREFERENCES_SAVING, PREFERENCES_SAVED, PREFERENCES_FAILED
} preferences_save_status_t;
static atomic_int s_preferences_save_status;
/* UI-owned pending flag; the worker reads only its immutable snapshot. */
static bool s_preferences_dirty;
static product_preferences_t s_preferences_saving;
/* PREFERENCE_SAVE_STATE_END */

#define PRODUCT_PREFERENCES_KEY "settings_v1"
typedef struct { uint8_t version; uint8_t values[7]; } preferences_record_t;
static const char *const s_preference_keys[] = {
    "volume", "spk_mute", "mic_mute", "mic_sens", "ack_voice", "sleep", "emoji"
};

static bool preferences_record_valid(const preferences_record_t *record)
{
    return record->version == 1 && record->values[0] <= 10 &&
        record->values[1] <= 1 && record->values[2] <= 1 &&
        record->values[3] >= 1 && record->values[3] <= 5 &&
        record->values[4] <= 1 && record->values[5] < 5 &&
        record->values[6] < sizeof(s_emoji_names) / sizeof(s_emoji_names[0]);
}

static esp_err_t preferences_read_record(nvs_handle_t nvs, preferences_record_t *record)
{
    *record = (preferences_record_t){.version = 1, .values = {7,0,0,4,0,1,0}};
    size_t size = sizeof(*record);
    esp_err_t err = nvs_get_blob(nvs, PRODUCT_PREFERENCES_KEY, record, &size);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        /* Older firmware persisted independent fields. Missing keys retain
         * defaults; unknown read errors must never authorize migration. */
        for (size_t i = 0; i < sizeof(record->values); ++i) {
            uint8_t value;
            err = nvs_get_u8(nvs, s_preference_keys[i], &value);
            if (err == ESP_OK) record->values[i] = value;
            else if (err != ESP_ERR_NVS_NOT_FOUND) return err;
        }
        size = sizeof(*record);
        err = ESP_OK;
    }
    if (err == ESP_OK && (size != sizeof(*record) || !preferences_record_valid(record)))
        err = ESP_ERR_INVALID_ARG;
    return err;
}

static esp_err_t preferences_write_record(nvs_handle_t nvs, const product_preferences_t *value)
{
    preferences_record_t record;
    esp_err_t err = preferences_read_record(nvs, &record);
    if (err == ESP_OK) err = nvs_set_blob(nvs, PRODUCT_PREFERENCES_KEY, &record, sizeof(record));
    else if (err == ESP_ERR_INVALID_ARG) err = ESP_OK; /* Explicit repair of corrupt settings. */
    for (size_t i = 0; err == ESP_OK && i < sizeof(record.values); ++i) {
        err = nvs_erase_key(nvs, s_preference_keys[i]);
        if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
    }
    record = (preferences_record_t){.version = 1, .values = {
        value->volume, value->speaker_muted, value->microphone_muted,
        value->microphone_sensitivity, value->acknowledgement_male,
        value->sleep_index, value->emoji_index}};
    if (err == ESP_OK) err = nvs_set_blob(nvs, PRODUCT_PREFERENCES_KEY, &record, sizeof(record));
    return err;
}

static void preferences_save_task(void *argument)
{
    (void)argument;
    esp_err_t err = ESP_ERR_INVALID_STATE;
    nvs_handle_t nvs = 0;
    if (!atomic_load(&s_factory_reset_requested) && config_store_write_begin()) {
        err = nvs_open(PRODUCT_NVS, NVS_READWRITE, &nvs);
        if (err == ESP_OK) err = preferences_write_record(nvs, &s_preferences_saving);
        if (err == ESP_OK) {
            err = atomic_load(&s_factory_reset_requested)
                ? ESP_ERR_INVALID_STATE : nvs_commit(nvs);
        }
        if (nvs != 0) nvs_close(nvs);
        config_store_write_end();
    }
    if (err != ESP_OK) ESP_LOGE(TAG, "settings save failed rc=%d", err);
    /* Publish only after the last storage access; reset uses this boundary. */
    atomic_store(&s_preferences_save_status,
                 err == ESP_OK ? PREFERENCES_SAVED : PREFERENCES_FAILED);
    vTaskDelete(NULL);
}

static void preferences_save(void)
{
    if (atomic_load(&s_factory_reset_requested)) return;
    if (atomic_load(&s_preferences_save_status) == PREFERENCES_SAVING) {
        s_preferences_dirty = true;
        return;
    }
    s_preferences_saving = s_preferences;
    s_preferences_dirty = false;
    atomic_store(&s_preferences_save_status, PREFERENCES_SAVING);
    /* The internal-stack worker owns flash I/O. UI may use a PSRAM stack. */
    if (xTaskCreatePinnedToCore(preferences_save_task, "product_nvs", 3072,
                                NULL, 1, NULL, 0) != pdPASS) {
        atomic_store(&s_preferences_save_status, PREFERENCES_FAILED);
    }
}

static void preferences_poll(void)
{
    if (atomic_load(&s_factory_reset_requested)) {
        return;
    }
    if (s_preferences_dirty &&
        atomic_load(&s_preferences_save_status) != PREFERENCES_SAVING) {
        preferences_save();
    }
}

static void preferences_load(void)
{
    nvs_handle_t nvs = 0;
    if (nvs_open(PRODUCT_NVS, NVS_READONLY, &nvs) == ESP_OK) {
        preferences_record_t record;
        if (preferences_read_record(nvs, &record) == ESP_OK) {
            s_preferences = (product_preferences_t){
                .volume = record.values[0], .speaker_muted = record.values[1] != 0,
                .microphone_muted = record.values[2] != 0,
                .microphone_sensitivity = record.values[3],
                .acknowledgement_male = record.values[4] != 0,
                .sleep_index = record.values[5], .emoji_index = record.values[6]};
        }
        nvs_close(nvs);
    }
    (void)starter_media_set_speaker_volume(s_preferences.volume);
    (void)starter_media_set_speaker_muted(s_preferences.speaker_muted);
    starter_media_set_microphone_muted(s_preferences.microphone_muted);
    (void)starter_media_set_microphone_sensitivity(
        s_preferences.microphone_sensitivity);
}

/* All product pages use a 320x240 logical layout, including nested controls
 * and later updates. Map geometry at the LVGL boundary on P4 only. Video
 * rendering lives in p4_video.c and already uses physical pixels. */
#if CONFIG_IDF_TARGET_ESP32P4
static lv_coord_t product_x(lv_coord_t value)
{
    /* Map the 320x240 design grid to the runtime display (480x320 on the
     * 3.5 board, 800x480 on the 4.3-C). */
    if (display_driver_width() == 800 && display_driver_height() == 480) {
        return (lv_coord_t)((int32_t)value * display_driver_height() / 240);
    }
    return (lv_coord_t)((int32_t)value * display_driver_width() / 320);
}
static lv_coord_t product_y(lv_coord_t value)
{
    return (lv_coord_t)((int32_t)value * display_driver_height() / 240);
}
static void product_set_pos(lv_obj_t *object, lv_coord_t x, lv_coord_t y)
{
    lv_obj_set_pos(object, product_x(x), product_y(y));
}
static void product_set_size(lv_obj_t *object, lv_coord_t w, lv_coord_t h)
{
    lv_obj_set_size(object, product_x(w), product_y(h));
}
static void product_set_width(lv_obj_t *object, lv_coord_t w)
{
    lv_obj_set_width(object, product_x(w));
}
static void product_set_height(lv_obj_t *object, lv_coord_t h)
{
    lv_obj_set_height(object, product_y(h));
}
static bool product_uses_centered_layout(void)
{
    return display_driver_width() == 800 && display_driver_height() == 480;
}
/* Video overlays use exact physical pixels so the touch target remains 48x48
 * on both supported P4 panels instead of inheriting the page scale. */
static void product_set_physical_pos(lv_obj_t *object, lv_coord_t x, lv_coord_t y)
{
    lv_obj_set_pos(object, x, y);
}
static void product_set_physical_size(lv_obj_t *object, lv_coord_t w, lv_coord_t h)
{
    lv_obj_set_size(object, w, h);
}
static lv_coord_t product_style_size(lv_coord_t value)
{
    return product_uses_centered_layout() ? product_y(value) : value;
}
static void product_set_style_radius(lv_obj_t *object,
                                     lv_coord_t value,
                                     lv_style_selector_t selector)
{
    lv_obj_set_style_radius(object,
                            value == LV_RADIUS_CIRCLE
                                ? value
                                : product_style_size(value),
                            selector);
}
static void product_set_style_pad_all(lv_obj_t *object,
                                      lv_coord_t value,
                                      lv_style_selector_t selector)
{
    lv_obj_set_style_pad_all(object, product_style_size(value), selector);
}
static void product_set_style_pad_top(lv_obj_t *object,
                                      lv_coord_t value,
                                      lv_style_selector_t selector)
{
    lv_obj_set_style_pad_top(object, product_style_size(value), selector);
}
static void product_set_style_pad_ver(lv_obj_t *object,
                                      lv_coord_t value,
                                      lv_style_selector_t selector)
{
    lv_obj_set_style_pad_ver(object, product_style_size(value), selector);
}
static void product_set_style_border_width(lv_obj_t *object,
                                           lv_coord_t value,
                                           lv_style_selector_t selector)
{
    lv_obj_set_style_border_width(object, product_style_size(value), selector);
}
static const lv_font_t *product_ui_font(void)
{
    return &XIAOTAI_PRODUCT_FONT;
}
static const lv_font_t *product_symbol_font(void)
{
#if LV_FONT_MONTSERRAT_28
    if (product_uses_centered_layout()) {
        return &lv_font_montserrat_28;
    }
#endif
    return &lv_font_montserrat_14;
}
static lv_obj_t *product_create_content(lv_obj_t *screen)
{
    if (!product_uses_centered_layout()) {
        return screen;
    }
    const lv_coord_t width = product_x(320);
    const lv_coord_t height = product_y(240);
    lv_obj_t *content = lv_obj_create(screen);
    lv_obj_set_pos(content, (display_driver_width() - width) / 2, 0);
    lv_obj_set_size(content, width, height);
    lv_obj_set_style_bg_opa(content, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(content, 0, 0);
    lv_obj_set_style_pad_all(content, 0, 0);
    lv_obj_clear_flag(content, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return content;
}
#define lv_obj_set_pos product_set_pos
#define lv_obj_set_size product_set_size
#define lv_obj_set_width product_set_width
#define lv_obj_set_height product_set_height
#define lv_obj_set_style_radius product_set_style_radius
#define lv_obj_set_style_pad_all product_set_style_pad_all
#define lv_obj_set_style_pad_top product_set_style_pad_top
#define lv_obj_set_style_pad_ver product_set_style_pad_ver
#define lv_obj_set_style_border_width product_set_style_border_width
#endif

#if !CONFIG_IDF_TARGET_ESP32P4
static const lv_font_t *product_ui_font(void)
{
    return &XIAOTAI_PRODUCT_FONT;
}
static const lv_font_t *product_symbol_font(void)
{
    return &lv_font_montserrat_14;
}
static lv_obj_t *product_create_content(lv_obj_t *screen)
{
    return screen;
}
#endif

/* Static controls use the same visual scale as fields on the current layout.
 * Dynamic platform text is assigned the complete 16 px CJK font explicitly. */
static const lv_font_t *product_button_font(void)
{
    return product_ui_font();
}

static void set_bg(lv_obj_t *object, lv_color_t color)
{
    lv_obj_set_style_bg_color(object, color, 0);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(object, 0, 0);
}

static lv_obj_t *make_label(lv_obj_t *parent,
                            const char *text,
                            lv_coord_t x,
                            lv_coord_t y,
                            lv_coord_t width,
                            lv_color_t color)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(label, width);
    lv_obj_set_pos(label, x, y);
    lv_obj_set_style_text_color(label, color, 0);
    lv_obj_set_style_text_font(label, product_ui_font(), 0);
    return label;
}

/* LVGL invalidates and lays out a label even when callers write the same text.
 * Periodic product ticks therefore compare first, especially for the clock and
 * the normally-empty activity label. */
static void label_set_text_if_changed(lv_obj_t *label, const char *text)
{
    if (label == NULL || text == NULL) {
        return;
    }
    const char *current = lv_label_get_text(label);
    if (current == NULL || strcmp(current, text) != 0) {
        lv_label_set_text(label, text);
    }
}

static lv_obj_t *make_button(lv_obj_t *parent,
                             const char *text,
                             lv_coord_t x,
                             lv_coord_t y,
                             lv_coord_t width,
                             lv_coord_t height,
                             product_action_t action);
static void set_object_visible(lv_obj_t *object, bool visible);
#ifdef CONFIG_STARTER_AQUARIUM
static bool aqua_handle_decision(lv_event_t *event,product_action_t action);
static bool aqua_standard_decision(lv_event_t *event, product_action_t action);
#endif
static void refresh_room_input_feedback(void);
static void refresh_room_controls(const starter_runtime_product_snapshot_t *room);
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
static struct {
    starter_product_contact_t target;
    uint32_t token;
    int64_t deadline;
} s_script_visit;
static uint32_t s_script_visit_token;
static bool aqua_script_owns_ai(const starter_runtime_status_t *status);
#endif
static void render_page(void);
#if CONFIG_IDF_TARGET_ESP32P4
static lv_timer_t *s_video_timer;
static bool s_video_timer_running;
static void product_video_timer_sync(void);
#endif
static void refresh_settings_controls(void);
static void refresh_call_controls(starter_runtime_status_t runtime,
                                  const starter_runtime_product_snapshot_t *product);
static const char *phase_text(starter_ai_ui_phase_t phase);
static void apply_expression(const char *emotion,
                             starter_ai_ui_phase_t phase,
                             uint8_t activity_level);

/* 普通功能页退出 AI；菜单、返回和诊断页保持会话。
 * 人际通话由更高优先级的状态机管理，绝不在页面导航中挂断。 */
static bool page_ends_ai(product_page_t page)
{
    return page == PAGE_CONTACTS || page == PAGE_CONTACT_DETAIL ||
           page == PAGE_EMOJIS || page == PAGE_EMOJI_PREVIEW ||
           page == PAGE_SETTINGS || page == PAGE_NETWORK;
}

static bool enter_page(product_page_t page)
{
    if (page_ends_ai(page)) {
        /* Queue even while the public snapshot says WAITING: a previous AI
         * start may already be queued. Runtime revalidates STOP, never ends calls. */
        esp_err_t err = starter_runtime_ai_stop();
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "page navigation rejected: AI stop queue full page=%u", (unsigned)page);
            return false;
        }
    }
    s_page = page;
    return true;
}

static void enter_settings_page(void)
{
    (void)enter_page(PAGE_SETTINGS);
}

static lv_obj_t *s_diagnostics_label;
static lv_obj_t *s_diagnostics_panel;
static unsigned s_diagnostics_tab;
static int64_t s_diagnostics_due_ms;
static EXT_RAM_BSS_ATTR char s_diagnostics_text[1400];
static void refresh_diagnostics(int64_t now);

static void set_voice_feedback_for(const char *text, int64_t now,
                                   int64_t duration_ms)
{
    s_wifi_notice = WIFI_NOTICE_NONE;
    (void)snprintf(s_voice_feedback, sizeof(s_voice_feedback), "%s",
                   text == NULL ? "" : text);
    s_voice_feedback_hide_ms = now + duration_ms;
}

static void set_voice_feedback(const char *text, int64_t now)
{
    set_voice_feedback_for(text, now, PRODUCT_VOICE_FEEDBACK_MS);
}

static void set_wifi_feedback(wifi_notice_t notice, int64_t now)
{
    const char *text = notice == WIFI_NOTICE_CONNECTED
                           ? PRODUCT_WIFI_CONNECTED_TEXT
                           : PRODUCT_WIFI_FAILED_TEXT;
    set_voice_feedback(text, now);
    s_wifi_notice = notice;
}

static void format_wake_debug(char *text, size_t size, const starter_voice_result_t *result)
{
    if (result == NULL || !result->acoustic_score_valid) {
        (void)snprintf(text, size, "手动启动");
        return;
    }
    unsigned score = result->probability_milli;
    unsigned threshold = result->threshold_milli;
    (void)snprintf(text, size, "语音唤醒 %u.%03u / 阈值 %u.%03u",
                   score / 1000, score % 1000, threshold / 1000, threshold % 1000);
}

static void show_wake_debug(const starter_voice_result_t *result, int64_t now)
{
#if !CONFIG_IDF_TARGET_ESP32P4
    if (s_display_mode != S3_DISPLAY_FULL) return;
#endif
    char text[80];
    format_wake_debug(text, sizeof(text), result);
    if (s_wake_debug_label == NULL) {
        s_wake_debug_label = make_label(lv_layer_top(), "", 8, 36, 304,
                                       lv_color_hex(0xFFFFFF));
        /* The top layer spans the display, outside the centred page content. */
        lv_obj_align(s_wake_debug_label, LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_set_y(s_wake_debug_label,
#if CONFIG_IDF_TARGET_ESP32P4
                     product_y(36)
#else
                     36
#endif
        );
        set_bg(s_wake_debug_label, lv_color_hex(0x163440));
        lv_obj_set_style_text_align(s_wake_debug_label, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_pad_ver(s_wake_debug_label, 4, 0);
        lv_obj_clear_flag(s_wake_debug_label, LV_OBJ_FLAG_CLICKABLE);
    }
    lv_label_set_text(s_wake_debug_label, text);
    lv_obj_clear_flag(s_wake_debug_label, LV_OBJ_FLAG_HIDDEN);
    s_wake_debug_hide_ms = now + 5000;
}

static void handle_voice_result(const starter_voice_result_t *result,
                                int64_t now)
{
    if (result == NULL || result->intent == STARTER_VOICE_INTENT_NONE) {
        return;
    }
    note_interaction();
    s_hint_visible = false;
    s_hint_due_ms = now + PRODUCT_HINT_PERIOD_MS;
    switch (result->intent) {
    case STARTER_VOICE_INTENT_WAKE_ONLY:
        {
            if (starter_media_status().microphone_muted ||
                (result->captured_ms != 0 && now - result->captured_ms > 1000)) {
                starter_media_cancel_ai_preroll(result->wake_token);
                ESP_LOGI(TAG, "wake rejected by product: muted or stale");
                break;
            }
            /*
             * “小钛” is deliberately a single, predictable action: open
             * the remote AI conversation.  Local commands remain available to
             * the developer console, but are no longer run from the live wake
             * path.  A foreground call owns the microphone and is never
             * interrupted by a wake detection.
             */
            starter_runtime_status_t status = starter_runtime_status_snapshot();
            if (status.state == STARTER_RUNTIME_WAITING ||
                status.state == STARTER_RUNTIME_H5_ACTIVE) {
                s_ai_history[0] = '\0';
                s_last_history_subtitle[0] = '\0';
#ifdef CONFIG_STARTER_AQUARIUM
                starter_runtime_aquarium_foreground(false);
#endif
                esp_err_t err = result->wake_token != 0 ?
                    starter_runtime_ai_start_from_wake(result->wake_token) :
                    starter_runtime_ai_start();
                if (err == ESP_OK) {
                    ESP_LOGI(TAG, "wake request queued token=%lu", (unsigned long)result->wake_token);
                    s_pending_ai_ack = (ai_ack_t){
                        .expires_ms = now + 1000,
                        .male = s_preferences.acknowledgement_male,
                        .wake_token = result->wake_token,
                        .expected_session = status.session_generation + 1U,
                    };
                    if (s_pending_ai_ack.expected_session == 0) s_pending_ai_ack.expected_session = 1;
                    s_wake_debug_session = s_pending_ai_ack.expected_session;
                    show_wake_debug(result, now);
                    /* The acknowledgement assets are 1.2--1.6 seconds.
                     * Do not keep the UI in a fake-success state after the
                     * clip has completed: the runtime state below owns the
                     * subsequent \"connecting\" / \"active\" status. */
                    set_voice_feedback_for("在呢。", now, 1700);
                } else {
                    starter_media_cancel_ai_preroll(result->wake_token);
                    set_voice_feedback("现在暂时不能开始对话", now);
                }
                s_page = PAGE_HOME_FACE;
                backlight_set(true);
                render_page();
            } else {
                starter_media_cancel_ai_preroll(result->wake_token);
                ESP_LOGI(TAG, "wake ignored while foreground state=%s",
                         starter_runtime_state_name(status.state));
                /* 已建立 AI 时，重复说唤醒词不应看起来像设备失灵：会话已经
                 * 占有麦克风，用户可以直接说“呼叫爸爸”。通话/H5 仍严格不
                 * 响应，防止前台媒体被误抢占。 */
                if (status.state == STARTER_RUNTIME_AI_CONNECTING ||
                    status.state == STARTER_RUNTIME_AI_ACTIVE) {
                    set_voice_feedback("我在听，请直接说。", now);
                    s_page = PAGE_HOME_FACE;
                    render_page();
                }
            }
        }
        break;
    case STARTER_VOICE_INTENT_OPEN_SETTINGS:
#if !CONFIG_IDF_TARGET_ESP32P4
        if (s_display_mode != S3_DISPLAY_FULL) break;
#endif
        enter_settings_page();
        render_page();
        break;
    case STARTER_VOICE_INTENT_VOLUME_UP:
        if (s_preferences.volume < 10U) {
            ++s_preferences.volume;
            (void)starter_media_set_speaker_volume(s_preferences.volume);
            preferences_save();
        }
        ESP_LOGI(TAG, "speaker volume=%u/10 (voice up)",
                 (unsigned)s_preferences.volume);
        {
            char feedback[32];
            (void)snprintf(feedback, sizeof(feedback), "音量已调至 %u",
                           s_preferences.volume);
            set_voice_feedback(feedback, now);
        }
        refresh_settings_controls();
        break;
    case STARTER_VOICE_INTENT_VOLUME_DOWN:
        if (s_preferences.volume > 0U) {
            --s_preferences.volume;
            (void)starter_media_set_speaker_volume(s_preferences.volume);
            preferences_save();
        }
        ESP_LOGI(TAG, "speaker volume=%u/10 (voice down)",
                 (unsigned)s_preferences.volume);
        {
            char feedback[32];
            (void)snprintf(feedback, sizeof(feedback), "音量已调至 %u",
                           s_preferences.volume);
            set_voice_feedback(feedback, now);
        }
        refresh_settings_controls();
        break;
    case STARTER_VOICE_INTENT_MUTE_UPLINK:
        /* 全局闭麦停止上行及本地唤醒；底层 AEC 采集仍继续。 */
        s_preferences.microphone_muted = true;
        starter_media_set_microphone_muted(true);
        (void)starter_runtime_call_set_microphone_muted(true);
        preferences_save();
        set_voice_feedback("已闭麦  |  本地唤醒暂停", now);
        s_page = PAGE_HOME_FACE;
        render_page();
        break;
    case STARTER_VOICE_INTENT_UNMUTE_UPLINK:
        s_preferences.microphone_muted = false;
        starter_media_set_microphone_muted(false);
        (void)starter_runtime_call_set_microphone_muted(false);
        preferences_save();
        set_voice_feedback("远程麦克风已开启", now);
        s_page = PAGE_HOME_FACE;
        render_page();
        break;
    case STARTER_VOICE_INTENT_OPEN_CONTACTS:
#if !CONFIG_IDF_TARGET_ESP32P4
        if (s_display_mode != S3_DISPLAY_FULL) break;
#endif
        (void)enter_page(PAGE_CONTACTS);
        (void)starter_runtime_contacts_refresh();
        render_page();
        break;
    case STARTER_VOICE_INTENT_REST:
        /* 休息不关网络、不重启，也不误挂正在进行的人际通话。 */
        {
            starter_runtime_state_t state = starter_runtime_status_snapshot().state;
            if (state == STARTER_RUNTIME_AI_CONNECTING ||
                state == STARTER_RUNTIME_AI_ACTIVE) {
                (void)starter_runtime_ai_stop();
            }
        }
        s_page = PAGE_HOME_FACE;
        s_voice_feedback[0] = '\0';
        s_wifi_notice = WIFI_NOTICE_NONE;
        render_page();
        s_audio_wake_guard_until_ms = now + PRODUCT_REST_AUDIO_GUARD_MS;
        backlight_set(false);
        break;
    case STARTER_VOICE_INTENT_START_AI_CHAT:
    case STARTER_VOICE_INTENT_CALL_CONTACT_REMOTE:
        {
            starter_runtime_status_t status = starter_runtime_status_snapshot();
            esp_err_t err = ESP_OK;
            if (status.state != STARTER_RUNTIME_AI_ACTIVE &&
                status.state != STARTER_RUNTIME_AI_CONNECTING) {
                s_ai_history[0] = '\0';
                s_last_history_subtitle[0] = '\0';
#ifdef CONFIG_STARTER_AQUARIUM
                starter_runtime_aquarium_foreground(false);
#endif
                err = starter_runtime_ai_start();
            }
            set_voice_feedback(
                err == ESP_OK
                    ? (result->intent == STARTER_VOICE_INTENT_CALL_CONTACT_REMOTE
                           ? "正在识别联系人…" : "正在连接 AI…")
                    : "现在暂时不能开始对话",
                now);
            s_page = PAGE_HOME_FACE;
            render_page();
            if (result->intent == STARTER_VOICE_INTENT_CALL_CONTACT_REMOTE) {
                ESP_LOGI(TAG, "remote contact recognition requested: target=%s",
                         result->call_target);
            }
        }
        break;
    default:
        break;
    }
    ESP_LOGI(TAG, "voice intent handled: %s",
             starter_voice_intent_name(result->intent));
}

static esp_err_t clear_product_preferences(void)
{
    nvs_handle_t nvs = 0;
    esp_err_t err = nvs_open(PRODUCT_NVS, NVS_READWRITE, &nvs);
    if (err == ESP_OK) err = nvs_erase_all(nvs);
    if (err == ESP_OK) err = nvs_commit(nvs);
    if (nvs != 0) nvs_close(nvs);
    return err;
}

static void factory_reset_task(void *argument)
{
    (void)argument;
    /* Do not erase while a previously accepted save can still commit. The UI
     * has already closed admission; fail for retry rather than block forever. */
    if (atomic_load(&s_preferences_save_status) == PREFERENCES_SAVING) {
        atomic_store(&s_factory_reset_status, FACTORY_RESET_FAILED);
        vTaskDelete(NULL);
        return;
    }
    if (!config_store_reset_begin()) {
        atomic_store(&s_factory_reset_status, FACTORY_RESET_FAILED);
        vTaskDelete(NULL);
        return;
    }
    esp_err_t config_err = runtime_config_recover_tirtc(NULL);
    esp_err_t endpoint_err = runtime_config_clear_endpoint();
    esp_err_t ntp_err = runtime_config_clear_ntp_server();
    esp_err_t wifi_err = wifi_manager_recover_credentials(NULL, NULL);
    /* Product preferences are cleared last so an already-queued async save
     * cannot repopulate them while the identity stores are being erased. */
    esp_err_t product_err = clear_product_preferences();

    if (product_err != ESP_OK || config_err != ESP_OK ||
        endpoint_err != ESP_OK || ntp_err != ESP_OK || wifi_err != ESP_OK) {
        config_store_reset_end(false);
        ESP_LOGE(TAG,
                 "device reset failed: product=%s config=%s endpoint=%s ntp=%s wifi=%s",
                 esp_err_to_name(product_err),
                 esp_err_to_name(config_err),
                 esp_err_to_name(endpoint_err),
                 esp_err_to_name(ntp_err),
                 esp_err_to_name(wifi_err));
        atomic_store(&s_factory_reset_status, FACTORY_RESET_FAILED);
        vTaskDelete(NULL);
        return;
    }

    config_store_reset_end(true);
    ESP_LOGW(TAG, "device user configuration cleared; restarting");
    vTaskDelay(pdMS_TO_TICKS(300));
    esp_restart();
}

static bool room_action_submitted(esp_err_t err)
{
    if (err == ESP_OK) {
        s_voice_feedback[0] = '\0';
        return true;
    }
    set_voice_feedback("请求未提交，请重试", monotonic_ms());
    return false;
}

static void start_home_wechat_quick_call(void)
{
    starter_runtime_product_snapshot_t snapshot = starter_runtime_product_snapshot();
    if (starter_runtime_wechat_quick_call() != ESP_OK) return;
    if (snapshot.wechat_contact_count == 0U) s_page = PAGE_WECHAT_QR;
}

#ifdef CONFIG_STARTER_AQUARIUM
static bool s_aqua_contact_origin;
#endif
static void on_action(lv_event_t *event)
{
    product_action_t action = (product_action_t)(uintptr_t)lv_event_get_user_data(event);
    product_page_t previous_page = s_page;
#ifdef CONFIG_STARTER_AQUARIUM
    if (action == ACTION_CONTACTS)
        s_aqua_contact_origin = s_page == PAGE_AQUARIUM;
    else if (action==ACTION_MENU || action==ACTION_HOME || action==ACTION_AI ||
             action==ACTION_EMOJIS || action==ACTION_SETTINGS || action==ACTION_AQUARIUM)
        s_aqua_contact_origin = false;
    if (s_page==PAGE_AQUARIUM && (action==ACTION_MENU || action==ACTION_HOME || action==ACTION_CONTACTS))
        (void)starter_runtime_aquarium_action(STARTER_AQUARIUM_CLOSE,0);
#endif
    note_interaction();
#ifdef CONFIG_STARTER_AQUARIUM
    if (aqua_standard_decision(event, action) || aqua_handle_decision(event,action)) return;
#endif
    if (action == ACTION_AI) {
        s_page = PAGE_AI_CHAT;
#ifdef CONFIG_STARTER_AQUARIUM
        starter_runtime_aquarium_foreground(false);
#endif
        starter_runtime_status_t status = starter_runtime_status_snapshot();
        if (status.state != STARTER_RUNTIME_AI_ACTIVE &&
            status.state != STARTER_RUNTIME_AI_CONNECTING) {
            s_ai_history[0] = '\0';
            s_last_history_subtitle[0] = '\0';
            (void)starter_runtime_ai_start();
        }
#ifdef CONFIG_STARTER_AQUARIUM
    } else if (action>=ACTION_AQUARIUM && action<=ACTION_AQUARIUM_FEED) {
        if (action==ACTION_AQUARIUM_MIC) return; /* Handled by the visit's header. */
        if (action==ACTION_AQUARIUM_CLOSE && s_page==PAGE_AQUARIUM) {
            aquarium_view_t view;
            if (!starter_runtime_aquarium_snapshot(&view)) return;
            if (view.phase!=AQUARIUM_HOME) {
                (void)starter_runtime_aquarium_action(STARTER_AQUARIUM_RETURN,0);
                return;
            }
        }
        if (action==ACTION_AQUARIUM_VISIT) {
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
            if (s_selected_target.source==STARTER_CONTACT_DEVICE
#ifndef CONFIG_STARTER_AQUARIUM_LUA_ONLY
                && starter_script_available(SCRIPT_COMPANION)
#endif
            ) {
                if (starter_runtime_aquarium_action(STARTER_AQUARIUM_OPEN,0)!=ESP_OK) return;
                if (!++s_script_visit_token) ++s_script_visit_token;
                s_script_visit.target=s_selected_target;
                s_script_visit.token=s_script_visit_token;
                s_script_visit.deadline=monotonic_ms()+1500;
                s_page=PAGE_AQUARIUM;
            } else
#endif
#ifndef CONFIG_STARTER_AQUARIUM_LUA_ONLY
            if (starter_runtime_aquarium_visit_target(&s_selected_target)==ESP_OK)
                s_page=PAGE_AQUARIUM;
#else
            return;
#endif
        } else {
            static const starter_aquarium_action_t intents[]={
                STARTER_AQUARIUM_OPEN,STARTER_AQUARIUM_CLOSE,STARTER_AQUARIUM_VISIT,
                STARTER_AQUARIUM_ACCEPT,STARTER_AQUARIUM_REJECT,STARTER_AQUARIUM_RETURN,
                STARTER_AQUARIUM_MIC,STARTER_AQUARIUM_FEED};
            if (starter_runtime_aquarium_action(intents[action-ACTION_AQUARIUM],0)==ESP_OK) {
                if (action!=ACTION_AQUARIUM&&action!=ACTION_AQUARIUM_CLOSE) return;
                s_page=action==ACTION_AQUARIUM_CLOSE?PAGE_MENU:PAGE_AQUARIUM;
            }
        }
#endif
    } else if (action == ACTION_MENU) {
        s_page = PAGE_MENU;
    } else if (action == ACTION_HOME) {
        s_page = PAGE_HOME_FACE;
    } else if (action == ACTION_CONTACTS) {
        s_contacts_page = 0U;
        if (enter_page(PAGE_CONTACTS)) (void)starter_runtime_contacts_refresh();
    } else if (action == ACTION_EMOJIS) {
        (void)enter_page(PAGE_EMOJIS);
    } else if (action == ACTION_SETTINGS) {
        enter_settings_page();
    } else if (action == ACTION_PREFERENCES_RETRY) {
        if (atomic_load(&s_preferences_save_status) == PREFERENCES_FAILED)
            preferences_save();
    } else if (action == ACTION_FACTORY_RESET) {
        atomic_store(&s_factory_reset_requested, false);
        atomic_store(&s_factory_reset_status, FACTORY_RESET_IDLE);
        s_page = PAGE_RESET_CONFIRM;
    } else if (action == ACTION_FACTORY_RESET_CANCEL) {
        atomic_store(&s_factory_reset_requested, false);
        enter_settings_page();
    } else if (action == ACTION_FACTORY_RESET_CONFIRM &&
               atomic_load(&s_factory_reset_status) != FACTORY_RESET_RUNNING) {
        atomic_store(&s_factory_reset_requested, true);
        atomic_store(&s_factory_reset_status, FACTORY_RESET_RUNNING);
        if (xTaskCreatePinnedToCore(factory_reset_task,
                                    "factory_reset",
                                    3072,
                                    NULL,
                                    3,
                                    NULL,
                                    0) != pdPASS) {
            atomic_store(&s_factory_reset_status, FACTORY_RESET_FAILED);
        }
    } else if (action == ACTION_NETWORK) {
        s_network_back_page = s_page == PAGE_SETTINGS ? PAGE_SETTINGS : PAGE_MENU;
        (void)enter_page(PAGE_NETWORK);
    } else if (action == ACTION_DIAGNOSTICS) {
        (void)enter_page(PAGE_DIAGNOSTICS);
    } else if (action == ACTION_WECHAT_QUICK) {
        start_home_wechat_quick_call();
    } else if (action == ACTION_ROOM) {
        s_voice_feedback[0] = '\0';
        s_page = PAGE_ROOM;
        s_room_members_page = 0;
        (void)starter_runtime_room_set_foreground(true);
        (void)starter_runtime_room_refresh();
    } else if (action == ACTION_ROOM_CREATE) {
        if (room_action_submitted(starter_runtime_room_create(""))) s_page = PAGE_ROOM;
        else render_page();
    } else if (action == ACTION_ROOM_CREATE_PASSWORD) {
        s_voice_feedback[0] = '\0';
        memset(s_room_input, 0, sizeof(s_room_input));
        s_room_input_create = true;
        s_page = PAGE_ROOM_PASSWORD;
    } else if (action == ACTION_ROOM_JOIN) {
        s_voice_feedback[0] = '\0';
        memset(s_room_input, 0, sizeof(s_room_input));
        memset(s_room_join_code, 0, sizeof(s_room_join_code));
        s_room_input_create = false;
        s_page = PAGE_ROOM_CODE;
    } else if (action == ACTION_ROOM_LEAVE) {
        s_voice_feedback[0] = '\0';
        s_page = PAGE_ROOM_LEAVE_CONFIRM;
    } else if (action == ACTION_ROOM_LEAVE_CONFIRM &&
               s_page == PAGE_ROOM_LEAVE_CONFIRM) {
        if (room_action_submitted(starter_runtime_room_leave())) {
            s_page = PAGE_ROOM;
        } else {
            render_page();
        }
    } else if (action == ACTION_ROOM_LEAVE_CANCEL) {
        s_voice_feedback[0] = '\0';
        s_page = PAGE_ROOM;
    } else if (action >= ACTION_ROOM_DIGIT_BASE &&
               action < ACTION_ROOM_DIGIT_BASE + 10) {
        size_t limit = s_page == PAGE_ROOM_CODE ? 6U : 4U;
        size_t used = strlen(s_room_input);
        if (used < limit) {
            s_room_input[used] = (char)('0' + action - ACTION_ROOM_DIGIT_BASE);
            s_room_input[used + 1U] = '\0';
        }
    } else if (action == ACTION_ROOM_INPUT_DELETE) {
        size_t used = strlen(s_room_input);
        if (used > 0U) s_room_input[used - 1U] = '\0';
    } else if (action == ACTION_ROOM_INPUT_SUBMIT) {
        if (s_page == PAGE_ROOM_CODE && strlen(s_room_input) == 6U) {
            (void)snprintf(s_room_join_code, sizeof(s_room_join_code), "%s",
                           s_room_input);
            memset(s_room_input, 0, sizeof(s_room_input));
            s_page = PAGE_ROOM_PASSWORD;
        } else if (s_page == PAGE_ROOM_PASSWORD &&
                   (strlen(s_room_input) == 4U ||
                    (!s_room_input_create && s_room_input[0] == '\0'))) {
            esp_err_t err = s_room_input_create
                ? starter_runtime_room_create(s_room_input)
                : starter_runtime_room_join(s_room_join_code, s_room_input);
            if (room_action_submitted(err)) s_page = PAGE_ROOM;
            else refresh_room_input_feedback();
        }
    } else if (action >= ACTION_DIAG_SYSTEM && action <= ACTION_DIAG_EVENTS) {
        s_diagnostics_tab = (unsigned)(action - ACTION_DIAG_SYSTEM);
        s_diagnostics_due_ms = 0;
        refresh_diagnostics(esp_timer_get_time() / 1000);
        if (s_diagnostics_panel != NULL) lv_obj_scroll_to_y(s_diagnostics_panel, 0, LV_ANIM_OFF);
    } else if (action == ACTION_VOLUME_DOWN && s_preferences.volume > 0U) {
        uint8_t requested = (uint8_t)(s_preferences.volume - 1U);
        if (starter_media_set_speaker_volume(requested) == ESP_OK) {
            s_preferences.volume = requested;
            preferences_save();
        } else {
            ESP_LOGW(TAG, "audio setting rejected: volume=%u", requested);
        }
    } else if (action == ACTION_VOLUME_UP && s_preferences.volume < 10U) {
        uint8_t requested = (uint8_t)(s_preferences.volume + 1U);
        if (starter_media_set_speaker_volume(requested) == ESP_OK) {
            s_preferences.volume = requested;
            preferences_save();
        } else {
            ESP_LOGW(TAG, "audio setting rejected: volume=%u", requested);
        }
    } else if (action == ACTION_SPEAKER_MUTE) {
        bool requested = !s_preferences.speaker_muted;
        if (starter_media_set_speaker_muted(requested) == ESP_OK) {
            s_preferences.speaker_muted = requested;
            preferences_save();
        } else {
            ESP_LOGW(TAG, "audio setting rejected: speaker_muted=%d", requested);
        }
    } else if (action == ACTION_MIC_MUTE) {
        s_preferences.microphone_muted = !s_preferences.microphone_muted;
        starter_media_set_microphone_muted(s_preferences.microphone_muted);
        preferences_save();
    } else if (action == ACTION_MIC_SENSITIVITY_DOWN &&
               s_preferences.microphone_sensitivity > 1U) {
        uint8_t requested = (uint8_t)(s_preferences.microphone_sensitivity - 1U);
        if (starter_media_set_microphone_sensitivity(requested) == ESP_OK) {
            s_preferences.microphone_sensitivity = requested;
            preferences_save();
        } else {
            ESP_LOGW(TAG, "audio setting rejected: microphone_sensitivity=%u", requested);
        }
    } else if (action == ACTION_MIC_SENSITIVITY_UP &&
               s_preferences.microphone_sensitivity < 5U) {
        uint8_t requested = (uint8_t)(s_preferences.microphone_sensitivity + 1U);
        if (starter_media_set_microphone_sensitivity(requested) == ESP_OK) {
            s_preferences.microphone_sensitivity = requested;
            preferences_save();
        } else {
            ESP_LOGW(TAG, "audio setting rejected: microphone_sensitivity=%u", requested);
        }
    } else if (action == ACTION_SLEEP) {
        s_preferences.sleep_index = (uint8_t)((s_preferences.sleep_index + 1U) %
            (sizeof(s_sleep_minutes) / sizeof(s_sleep_minutes[0])));
        preferences_save();
    } else if (action == ACTION_ACK_VOICE) {
        s_preferences.acknowledgement_male = !s_preferences.acknowledgement_male;
        preferences_save();
    } else if (action == ACTION_EMOJI_APPLY) {
        s_preferences.emoji_index = s_preview_emoji;
        s_prefer_local_expression = true;
        preferences_save();
        s_page = PAGE_HOME_FACE;
    } else if (action == ACTION_NETWORK_BACK) {
        s_page = s_network_back_page;
    } else if (action == ACTION_CALL_ACCEPT) {
        (void)starter_runtime_call_accept();
    } else if (action == ACTION_CALL_REJECT) {
        (void)starter_runtime_call_reject();
    } else if (action == ACTION_CALL_HANGUP) {
        (void)starter_runtime_call_hangup();
    } else if (action == ACTION_CALL_MUTE) {
        s_preferences.microphone_muted = !s_preferences.microphone_muted;
        starter_media_set_microphone_muted(s_preferences.microphone_muted);
        (void)starter_runtime_call_set_microphone_muted(
            s_preferences.microphone_muted);
        preferences_save();
    } else if (action == ACTION_AI_BACK) {
        s_page = PAGE_MENU;
#if CONFIG_IDF_TARGET_ESP32P4
    } else if (action == ACTION_CALL_CAMERA) {
        starter_runtime_status_t runtime = starter_runtime_status_snapshot();
        starter_runtime_product_snapshot_t product = starter_runtime_product_snapshot();
        if (starter_runtime_call_set_camera_enabled(runtime.session_generation,
                !product.call_camera_enabled) != ESP_OK)
            ESP_LOGW(TAG, "camera control queue busy; state unchanged");
    } else if (action == ACTION_CALL_ROTATE) {
        starter_runtime_status_t runtime = starter_runtime_status_snapshot();
        starter_runtime_product_snapshot_t product =
            starter_runtime_product_snapshot();
        if (runtime.state == STARTER_RUNTIME_CALL_ACTIVE &&
            product.call_video && !product.call_wechat) {
            uint16_t rotation = 0U;
            esp_err_t ret = p4_video_rotate_remote_clockwise(&rotation);
            if (ret == ESP_OK) {
                char hint[24];
                s_call_rotation_hint = rotation;
                s_call_rotation_hint_hide_ms =
                    monotonic_ms() + PRODUCT_CALL_ROTATION_HINT_MS;
                (void)snprintf(hint, sizeof(hint), "已旋转 %u°",
                               (unsigned)rotation);
                label_set_text_if_changed(s_call_rotation_hint_label, hint);
                set_object_visible(s_call_rotation_hint_label, true);
            } else {
                ESP_LOGW(TAG, "local video rotation ignored: %s",
                         esp_err_to_name(ret));
            }
        }
#endif
    } else if (action == ACTION_CONTACTS_BACK) {
        (void)enter_page(PAGE_CONTACTS);
    } else if (action == ACTION_CONTACTS_PREVIOUS) {
        if (s_contacts_page > 0U) s_contacts_page--;
    } else if (action == ACTION_CONTACTS_NEXT) {
        starter_runtime_product_snapshot_t product =
            starter_runtime_product_snapshot();
        uint8_t page_count = product.contact_count == 0U ? 1U :
            (uint8_t)((product.contact_count + CONTACTS_PER_PAGE - 1U) /
                      CONTACTS_PER_PAGE);
        if (s_contacts_page + 1U < page_count) s_contacts_page++;
    } else if (action == ACTION_ROOM_PREVIOUS) {
        if (s_room_members_page > 0U) --s_room_members_page;
    } else if (action == ACTION_ROOM_NEXT) {
        starter_runtime_product_snapshot_t room = starter_runtime_product_snapshot();
        if ((s_room_members_page + 1U) * 3U < room.room_member_count)
            ++s_room_members_page;
    } else if (action == ACTION_VOICE_CALL || action == ACTION_VIDEO_CALL) {
        const bool video = action == ACTION_VIDEO_CALL;
#ifdef CONFIG_STARTER_AQUARIUM
        const bool from_aquarium = s_aqua_contact_origin &&
                                   s_selected_target.source == STARTER_CONTACT_DEVICE;
        s_aqua_contact_origin = false;
        if (starter_runtime_call_target(&s_selected_target, video) == ESP_OK && from_aquarium) {
            /* Runtime consumes the ordinary dial before opening its aquarium view. */
            (void)starter_runtime_aquarium_action(STARTER_AQUARIUM_OPEN, 0);
            s_page = PAGE_AQUARIUM;
        }
#else
        (void)starter_runtime_call_target(&s_selected_target, video);
#endif
    } else if (action >= ACTION_CONTACT_CALL_BASE &&
               action < ACTION_CONTACT_CALL_BASE + STARTER_PRODUCT_CONTACTS_MAX) {
        s_selected_contact = (uint8_t)(action - ACTION_CONTACT_CALL_BASE);
        if (s_selected_contact >= s_displayed_contact_count) return;
        s_selected_target = s_displayed_contacts[s_selected_contact];
        (void)enter_page(PAGE_CONTACT_DETAIL);
    } else if (action >= ACTION_CONTACT_BASE &&
               action < ACTION_CONTACT_BASE + STARTER_PRODUCT_CONTACTS_MAX) {
        s_selected_contact = (uint8_t)(action - ACTION_CONTACT_BASE);
        if (s_selected_contact >= s_displayed_contact_count) return;
        s_selected_target = s_displayed_contacts[s_selected_contact];
        (void)enter_page(PAGE_CONTACT_DETAIL);
    } else if (action >= ACTION_EMOJI_BASE &&
               action < ACTION_EMOJI_BASE +
                            sizeof(s_emoji_names) / sizeof(s_emoji_names[0])) {
        s_preview_emoji = (uint8_t)(action - ACTION_EMOJI_BASE);
        (void)enter_page(PAGE_EMOJI_PREVIEW);
    }
    /* A settings adjustment is a local label mutation, not a new screen.
     * Recreating the complete object tree here made repeated +/- taps visibly
     * jittery and competed with the audio path. Page transitions still use the
     * existing conservative renderer until the remaining pages are migrated. */
    if (s_page != previous_page ||
        (action >= ACTION_ROOM_DIGIT_BASE && action < ACTION_ROOM_DIGIT_BASE + 10) ||
        action == ACTION_ROOM_INPUT_DELETE ||
        action == ACTION_CONTACTS_PREVIOUS ||
        action == ACTION_CONTACTS_NEXT ||
        action == ACTION_FACTORY_RESET_CONFIRM) {
        render_page();
    } else if (s_page == PAGE_ROOM) {
        starter_runtime_product_snapshot_t room = starter_runtime_product_snapshot();
        refresh_room_controls(&room);
    } else if (s_page == PAGE_SETTINGS) {
        refresh_settings_controls();
    } else if (s_page == PAGE_CALL) {
        starter_runtime_product_snapshot_t product =
            starter_runtime_product_snapshot();
        refresh_call_controls(starter_runtime_status_snapshot(), &product);
    }
}

static lv_obj_t *make_button(lv_obj_t *parent,
                             const char *text,
                             lv_coord_t x,
                             lv_coord_t y,
                             lv_coord_t width,
                             lv_coord_t height,
                             product_action_t action)
{
    lv_obj_t *button = lv_btn_create(parent);
    lv_obj_set_pos(button, x, y);
    lv_obj_set_size(button, width, height);
#if CONFIG_IDF_TARGET_ESP32S3
    /* Compact layout gaps reserve two pixels per side for touch tolerance. */
    lv_obj_set_ext_click_area(button, 2);
#endif
    lv_obj_set_style_radius(button, 12, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(0x17313D), 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(0x205064), LV_STATE_PRESSED);
    lv_obj_add_event_cb(button, on_action, LV_EVENT_CLICKED, (void *)(uintptr_t)action);
    lv_obj_t *label = lv_label_create(button);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, product_button_font(), 0);
    lv_obj_center(label);
    return button;
}

static lv_obj_t *make_menu_button(lv_obj_t *parent,
                                  const char *text,
                                  lv_coord_t x,
                                  lv_coord_t y,
                                  lv_coord_t width,
                                  lv_coord_t height,
                                  product_action_t action)
{
    lv_obj_t *button = make_button(parent, text, x, y, width, height, action);
    lv_obj_t *label = lv_obj_get_child(button, 0);
    if (label != NULL) {
        lv_obj_set_style_text_font(label, product_ui_font(), 0);
    }
    return button;
}

static lv_obj_t *make_settings_stepper(lv_obj_t *parent,
                                       const char *text,
                                       lv_coord_t y,
                                       product_action_t down,
                                       product_action_t up)
{
    (void)make_button(parent, "-", 8, y, 42, 38, down);
    lv_obj_t *label = make_label(parent, text, 72, y + 5, 176,
                                 lv_color_hex(0xFFFFFF));
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    (void)make_button(parent, "+", 270, y, 42, 38, up);
    return label;
}

static void set_button_text(lv_obj_t *button, const char *text)
{
    if (button == NULL) {
        return;
    }
    lv_obj_t *label = lv_obj_get_child(button, 0);
    if (label != NULL) {
        lv_label_set_text(label, text);
    }
}

static void set_object_visible(lv_obj_t *object, bool visible)
{
    if (object == NULL) {
        return;
    }
    if (visible) {
        lv_obj_clear_flag(object, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
    }
}

static void refresh_settings_controls(void)
{
    if (s_page != PAGE_SETTINGS || s_settings_volume == NULL) {
        return;
    }
    char text[48];
    (void)snprintf(text, sizeof(text), XIAOTAI_UI_VOLUME "  %u / 10", s_preferences.volume);
    lv_label_set_text(s_settings_volume, text);
    (void)snprintf(text, sizeof(text), "扬声器：%s",
                   s_preferences.speaker_muted ? "已关闭" : "已开启");
    set_button_text(s_settings_speaker, text);
    (void)snprintf(text, sizeof(text), "麦克风：%s",
                   s_preferences.microphone_muted ? "已关闭" : "已开启");
    set_button_text(s_settings_microphone, text);
    (void)snprintf(text, sizeof(text), XIAOTAI_UI_SENSITIVITY "  %u / 5",
                   s_preferences.microphone_sensitivity);
    lv_label_set_text(s_settings_microphone_sensitivity, text);
    (void)snprintf(text, sizeof(text), "自动息屏  %s",
                   s_sleep_names[s_preferences.sleep_index]);
    set_button_text(s_settings_sleep, text);
    (void)snprintf(text, sizeof(text), "回应声：%s",
                   s_preferences.acknowledgement_male ? "男声" : "女声");
    set_button_text(s_settings_acknowledgement, text);
}

static lv_obj_t *make_home_menu_button(lv_obj_t *parent)
{
    /* HOME_MENU_FLOATING_DOTS: enlarged S3 target with quiet visual chrome. */
    lv_obj_t *button = lv_btn_create(parent);
#if CONFIG_IDF_TARGET_ESP32S3
    lv_obj_set_pos(button, 264, 186);
    lv_obj_set_size(button, 48, 48);
#else
    lv_obj_set_pos(button, 268, 188);
    lv_obj_set_size(button, 40, 40);
#endif
    lv_obj_set_style_radius(button, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_all(button, 0, 0);
    lv_obj_set_style_border_width(button, 0, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(0x17313D), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(button, LV_OPA_40, LV_STATE_PRESSED);
    lv_obj_add_event_cb(button, on_action, LV_EVENT_CLICKED,
                        (void *)(uintptr_t)ACTION_MENU);
    for (uint8_t i = 0; i < 3U; ++i) {
        lv_obj_t *dot = lv_obj_create(button);
#if CONFIG_IDF_TARGET_ESP32S3
        lv_obj_set_pos(dot, (lv_coord_t)(11 + i * 10), 21);
#else
        lv_obj_set_pos(dot, (lv_coord_t)(7 + i * 10), 17);
#endif
        lv_obj_set_size(dot, 5, 5);
        set_bg(dot, lv_color_hex(0x72DEF8));
        lv_obj_set_style_bg_opa(dot, LV_OPA_80, 0);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_clear_flag(dot, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    }
    return button;
}

/* Shared alpha4 artwork; native-size variants require no runtime scaling. */
static const lv_img_dsc_t s_wechat_call_icon = {
    .header.always_zero = 0,
    .header.w = XIAOTAI_WECHAT_CALL_SMALL_WIDTH,
    .header.h = XIAOTAI_WECHAT_CALL_SMALL_HEIGHT,
    .data_size = sizeof(xiaotai_wechat_call_small),
    .header.cf = LV_IMG_CF_ALPHA_4BIT,
    .data = xiaotai_wechat_call_small,
};

#if CONFIG_IDF_TARGET_ESP32P4
static const lv_img_dsc_t s_wechat_call_icon_big = {
    .header.always_zero = 0,
    .header.w = XIAOTAI_WECHAT_CALL_BIG_WIDTH,
    .header.h = XIAOTAI_WECHAT_CALL_BIG_HEIGHT,
    .data_size = sizeof(xiaotai_wechat_call_big),
    .header.cf = LV_IMG_CF_ALPHA_4BIT,
    .data = xiaotai_wechat_call_big,
};
#endif

static lv_obj_t *make_home_wechat_button(lv_obj_t *parent)
{
    /* HOME_WECHAT_CALL_ICON / HOME_WECHAT_COMPOSITE_BITMAP: a single image
     * communicates WeChat calling without clipped text or layered glyphs. */
    lv_obj_t *button = lv_btn_create(parent);
#if CONFIG_IDF_TARGET_ESP32S3
    lv_obj_set_pos(button, 264, 134);
    lv_obj_set_size(button, 48, 48);
#else
    lv_obj_set_pos(button, 268, 137);
    lv_obj_set_size(button, 40, 40);
#endif
    lv_obj_set_style_radius(button, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_all(button, 0, 0);
    lv_obj_set_style_border_width(button, 1, 0);
    lv_obj_set_style_border_color(button, lv_color_hex(XIAOTAI_WECHAT_CALL_BORDER), 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(XIAOTAI_WECHAT_CALL_BACKGROUND), 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(XIAOTAI_WECHAT_CALL_PRESSED), LV_STATE_PRESSED);
    lv_obj_add_event_cb(button, on_action, LV_EVENT_CLICKED,
                        (void *)(uintptr_t)ACTION_WECHAT_QUICK);
    lv_obj_t *icon = lv_img_create(button);
#if CONFIG_IDF_TARGET_ESP32P4
    if (xiaotai_wechat_call_use_big(display_driver_height())) {
        lv_img_set_src(icon, &s_wechat_call_icon_big);
    } else
#endif
    {
        lv_img_set_src(icon, &s_wechat_call_icon);
    }
    lv_obj_set_style_img_recolor(icon, lv_color_hex(XIAOTAI_WECHAT_CALL_FOREGROUND), 0);
    lv_obj_set_style_img_recolor_opa(icon, LV_OPA_COVER, 0);
    lv_obj_center(icon);
    lv_obj_clear_flag(icon, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return button;
}

static lv_obj_t *make_header_back_button(lv_obj_t *parent,
                                         product_action_t action)
{
    /* HEADER_BACK_NATIVE_CHEVRON: built-in LVGL symbol, never a CJK tofu box. */
    s_header_has_back = true;
    lv_obj_t *button = lv_btn_create(parent);
#if CONFIG_IDF_TARGET_ESP32S3
    lv_obj_set_pos(button, 2, 0);
    lv_obj_set_size(button, 48, 36);
    lv_obj_set_ext_click_area(button, 2);
#else
    lv_obj_set_pos(button, 4, 2);
    lv_obj_set_size(button, 40, 34);
#endif
    lv_obj_set_style_radius(button, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_all(button, 0, 0);
    lv_obj_set_style_border_width(button, 0, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(0x17313D), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(button, LV_OPA_40, LV_STATE_PRESSED);
    lv_obj_add_event_cb(button, on_action, LV_EVENT_CLICKED,
                        (void *)(uintptr_t)action);
    lv_obj_t *chevron = lv_label_create(button);
    lv_label_set_text(chevron, LV_SYMBOL_LEFT);
    lv_obj_set_style_text_font(chevron, product_symbol_font(), 0);
    lv_obj_set_style_text_color(chevron, lv_color_hex(0x72DEF8), 0);
    lv_obj_center(chevron);
    return button;
}

static void on_screen_event(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_PRESSED) {
        note_interaction();
    } else if (code == LV_EVENT_GESTURE &&
               (s_page == PAGE_HOME_FACE || s_page == PAGE_HOME_CLOCK)) {
        lv_dir_t direction = lv_indev_get_gesture_dir(lv_indev_get_act());
        if (direction == LV_DIR_LEFT || direction == LV_DIR_RIGHT) {
            s_page = s_page == PAGE_HOME_FACE ? PAGE_HOME_CLOCK : PAGE_HOME_FACE;
            s_last_gesture_ms = monotonic_ms();
            render_page();
        }
    }
}

static void on_page_indicator(lv_event_t *event)
{
    (void)event;
    note_interaction();
    if (s_page == PAGE_HOME_FACE || s_page == PAGE_HOME_CLOCK) {
        s_page = s_page == PAGE_HOME_FACE ? PAGE_HOME_CLOCK : PAGE_HOME_FACE;
        render_page();
    }
}

static void on_home_tap(lv_event_t *event)
{
    (void)event;
    if (monotonic_ms() - s_last_gesture_ms < 350) {
        return;
    }
    note_interaction();
    s_hint_visible = false;
    s_hint_due_ms = monotonic_ms() + PRODUCT_HINT_PERIOD_MS;
    starter_runtime_status_t status = starter_runtime_status_snapshot();
    if (status.state != STARTER_RUNTIME_AI_ACTIVE &&
        status.state != STARTER_RUNTIME_AI_CONNECTING) {
        s_ai_history[0] = '\0';
        s_last_history_subtitle[0] = '\0';
        (void)starter_runtime_ai_start();
    }
    /* 首页轻触只启动会话；聆听、思考和回复都留在表情主页。 */
    s_page = PAGE_HOME_FACE;
    render_page();
}

static void ringtone_report_result(esp_err_t err)
{
    if (err == ESP_OK) return;
    /* Active media, mute and explicit cancellation intentionally reject prompts. */
    if (err != ESP_ERR_INVALID_STATE)
        ESP_LOGW(TAG, "call ringtone playback failed: %s", esp_err_to_name(err));
    vTaskDelay(pdMS_TO_TICKS(100));
}

#if !CONFIG_IDF_TARGET_ESP32P4
static void play_reduced_feedback_tone(void)
{
    /* One quiet, descending cue through the same mute/volume and epoch gate
     * as spoken acknowledgements. Never play over a new media owner. */
    uint32_t epoch = starter_media_playback_epoch();
    if (starter_runtime_status_snapshot().state != STARTER_RUNTIME_WAITING) return;
    int16_t pcm[480];
    for (unsigned i = 0; i < sizeof(pcm) / sizeof(pcm[0]); ++i) {
        unsigned period = i < 240U ? 16U : 24U;
        int16_t amplitude = (480U - i) * 2U;
        pcm[i] = i % period < period / 2U ? amplitude : -amplitude;
    }
    ringtone_report_result(starter_media_play_pcm8k_at_epoch(pcm, 480U, epoch));
}
#endif

static void call_ring_task(void *argument)
{
    (void)argument;
    call_ring_kind_t logged_kind = CALL_RING_NONE;
    for (;;) {
        const uint8_t *start = NULL;
        const uint8_t *end = NULL;
        call_ring_kind_t ring_kind = s_call_ring_kind;
        ai_ack_t ack = {0};
        if (ring_kind == CALL_RING_NONE && s_ai_ack_queue != NULL &&
            xQueueReceive(s_ai_ack_queue, &ack, 0) == pdTRUE) {
            starter_runtime_status_t status = starter_runtime_status_snapshot();
            if (esp_timer_get_time() / 1000 <= ack.expires_ms &&
                status.state == STARTER_RUNTIME_AI_CONNECTING &&
                status.session_generation == ack.expected_session) {
                if (ack.wake_token == 0 || starter_media_begin_ai_ack(ack.wake_token))
                    ring_kind = CALL_RING_AI_ACK;
            } else {
                starter_media_finish_ai_ack(ack.wake_token);
            }
        }
#if !CONFIG_IDF_TARGET_ESP32P4
        if (atomic_exchange(&s_reduced_feedback_tone, false) && ring_kind == CALL_RING_NONE) {
            play_reduced_feedback_tone();
        }
#endif
        if (ring_kind != logged_kind) {
            ESP_LOGI(TAG, "call ringtone %s",
                     ring_kind == CALL_RING_OUTGOING ? "outgoing" :
                     ring_kind == CALL_RING_INCOMING ? "incoming" : "stopped");
            logged_kind = ring_kind;
        }
        if (ring_kind == CALL_RING_OUTGOING) {
            start = kids_watch_outgoing_tiny_wav_start;
            end = kids_watch_outgoing_tiny_wav_end;
        } else if (ring_kind == CALL_RING_INCOMING) {
            start = kids_watch_incoming_tiny_wav_start;
            end = kids_watch_incoming_tiny_wav_end;
        } else if (ring_kind == CALL_RING_AI_ACK) {
            if (ack.male) {
                start = ai_ack_male_8k_wav_start;
                end = ai_ack_male_8k_wav_end;
            } else {
                start = ai_ack_female_8k_wav_start;
                end = ai_ack_female_8k_wav_end;
            }
            ESP_LOGI(TAG, "AI acknowledgement voice=%s",
                     ack.male ? "male" : "female");
        } else {
            vTaskDelay(pdMS_TO_TICKS(80));
            continue;
        }
        size_t bytes = (size_t)(end - start);
        if (bytes <= WAV_PCM_OFFSET || ((bytes - WAV_PCM_OFFSET) & 1U) != 0U) {
            ESP_LOGE(TAG, "invalid call ringtone asset");
            if (ring_kind == CALL_RING_AI_ACK) starter_media_finish_ai_ack(ack.wake_token);
            s_call_ring_kind = CALL_RING_NONE;
            continue;
        }
        /* tiny WAV assets are PCM 8 kHz / 16-bit / mono. */
        esp_err_t err = ring_kind == CALL_RING_AI_ACK ?
            starter_media_play_pcm8k_at_epoch(
                (const int16_t *)(start + WAV_PCM_OFFSET),
                (bytes - WAV_PCM_OFFSET) / sizeof(int16_t), ack.playback_epoch) :
            starter_media_play_pcm8k(
            (const int16_t *)(start + WAV_PCM_OFFSET),
            (bytes - WAV_PCM_OFFSET) / sizeof(int16_t));
        if (ring_kind == CALL_RING_AI_ACK) {
            starter_media_finish_ai_ack(ack.wake_token);
            ESP_LOGI(TAG, "AI acknowledgement complete token=%lu rc=%d",
                     (unsigned long)ack.wake_token, (int)err);
        }
        ringtone_report_result(err);
        /* One-shot acknowledgement was consumed before playback. Cancellation,
         * silence or a busy output never leaves it pending for another session. */
    }
}

static void render_header_status(lv_obj_t *screen)
{
    /*
     * HOME_WIFI_REAL_RSSI / HOME_WIFI_SIGNAL_BARS /
     * HOME_WIFI_ICON_ONLY_RIGHT: signal quality without a noisy numeric value.
     */
    s_wifi_signal = lv_obj_create(screen);
    lv_obj_set_pos(s_wifi_signal, 292, 5);
    lv_obj_set_size(s_wifi_signal, 22, 24);
    lv_obj_set_style_bg_opa(s_wifi_signal, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_wifi_signal, 0, 0);
    lv_obj_set_style_pad_all(s_wifi_signal, 0, 0);
    lv_obj_clear_flag(s_wifi_signal,
                      LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
#if CONFIG_TIRTC_NETWORK_4G
    for (uint8_t i = 0; i < 4U; ++i) {
        lv_coord_t height = (lv_coord_t)(4 + i * 3);
        s_wifi_signal_bars[i] = lv_obj_create(s_wifi_signal);
        lv_obj_set_pos(s_wifi_signal_bars[i], (lv_coord_t)(i * 5),
                       (lv_coord_t)(19 - height));
        lv_obj_set_size(s_wifi_signal_bars[i], 3, height);
        set_bg(s_wifi_signal_bars[i], lv_color_hex(0x29424C));
        lv_obj_set_style_radius(s_wifi_signal_bars[i], 1, 0);
        lv_obj_clear_flag(s_wifi_signal_bars[i],
                          LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    }
#else
    /* Use LVGL's native Wi-Fi glyph so its orientation and proportions are
     * consistent with the rest of the symbol font (the 🛜 visual). */
    lv_obj_t *wifi_glyph = lv_label_create(s_wifi_signal);
    lv_label_set_text(wifi_glyph, LV_SYMBOL_WIFI);
    lv_obj_set_style_text_font(wifi_glyph, product_symbol_font(), 0);
    lv_obj_set_style_text_color(wifi_glyph, lv_color_hex(0x78F0CF), 0);
    lv_obj_align(wifi_glyph, LV_ALIGN_CENTER, 0, 0);
    lv_obj_clear_flag(wifi_glyph, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    s_wifi_signal_bars[0] = wifi_glyph;
    for (uint8_t i = 1; i < 4U; ++i) {
        s_wifi_signal_bars[i] = NULL;
    }
#endif

    s_clock = make_label(screen, "--:--", 224, 8, 58,
                         lv_color_hex(0x91B0BC));
    lv_obj_set_style_text_align(s_clock, LV_TEXT_ALIGN_RIGHT, 0);
}

static void render_header(lv_obj_t *screen, const char *title)
{
    lv_coord_t title_x = s_header_has_back ? 50 : 14;
    lv_coord_t title_width = s_header_has_back ? 154 : 190;
    if (strcmp(title, "小钛") == 0) {
        /* HOME_BRAND_ROBOT_MARK: code-native product mark, no bitmap asset. */
        lv_obj_t *mark = lv_obj_create(screen);
        lv_obj_set_pos(mark, 14, 7);
        lv_obj_set_size(mark, 20, 20);
        set_bg(mark, lv_color_hex(0x72DEF8));
        lv_obj_set_style_radius(mark, 6, 0);
        lv_obj_set_style_pad_all(mark, 0, 0);
        lv_obj_clear_flag(mark, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        for (uint8_t i = 0; i < 2U; ++i) {
            lv_obj_t *eye = lv_obj_create(mark);
            lv_obj_set_pos(eye, (lv_coord_t)(4 + i * 9), 7);
            lv_obj_set_size(eye, 3, 5);
            set_bg(eye, lv_color_hex(0x07151C));
            lv_obj_set_style_radius(eye, LV_RADIUS_CIRCLE, 0);
            lv_obj_clear_flag(eye, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        }
        title_x = 40;
        title_width = 164;
    }
    s_header_title = make_label(screen, title, title_x, 8, title_width,
                                lv_color_hex(0xBFE9F3));
    lv_label_set_long_mode(s_header_title, LV_LABEL_LONG_DOT);
    lv_obj_set_height(s_header_title, 22);

    render_header_status(screen);
}

static void create_expression_face(lv_obj_t *parent,
                                   lv_coord_t x,
                                   lv_coord_t y)
{
    if (s_face_canvas_buffer == NULL) {
        s_face_canvas_buffer = heap_caps_calloc(
            FACE_CANVAS_W * FACE_CANVAS_H, sizeof(*s_face_canvas_buffer),
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_face_canvas_buffer == NULL) {
        ESP_LOGE(TAG, "face canvas allocation failed");
        return;
    }
    s_face = lv_canvas_create(parent);
    lv_canvas_set_buffer(s_face, s_face_canvas_buffer,
                         FACE_CANVAS_W, FACE_CANVAS_H,
                         LV_IMG_CF_TRUE_COLOR);
    lv_obj_set_pos(s_face, x, y);
#if CONFIG_IDF_TARGET_ESP32P4
    /* Canvas pixels stay logical; scale uniformly, then centre the visible
     * image inside its horizontally expanded layout box (no face stretching). */
    uint16_t zoom = (uint16_t)(256 * display_driver_height() / 240);
    lv_img_set_pivot(s_face, 0, 0);
    lv_img_set_zoom(s_face, zoom);
    lv_obj_set_style_translate_x(s_face,
        (product_x(FACE_CANVAS_W) - FACE_CANVAS_W * zoom / 256) / 2, 0);
#endif
    lv_obj_clear_flag(s_face, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_canvas_fill_bg(s_face, lv_color_hex(HOME_BACKGROUND_COLOR), LV_OPA_COVER);
}

static void on_recognition_switch(lv_event_t *event)
{
    (void)event;
    starter_recognition_set_local_enabled(!starter_recognition_local_enabled());
    note_interaction();
}

static void recognition_icon_bar(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                                 lv_coord_t width, lv_coord_t height)
{
    lv_obj_t *bar = lv_obj_create(parent);
    lv_obj_set_pos(bar, x, y);
    lv_obj_set_size(bar, width, height);
    lv_obj_set_style_pad_all(bar, 0, 0);
    set_bg(bar, lv_color_hex(0x29424C));
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    s_recognition_icon_parts[s_recognition_icon_part_count++] = bar;
}

static void render_recognition_switch(lv_obj_t *screen)
{
    if (!XIAOTAI_RECOGNITION_HOME_SWITCH) return;
    s_recognition_icon = lv_obj_create(screen);
    lv_obj_set_pos(s_recognition_icon, 205, 3);
    lv_obj_set_size(s_recognition_icon, 28, 28);
    lv_obj_set_style_bg_opa(s_recognition_icon, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_recognition_icon, 0, 0);
    lv_obj_set_style_pad_all(s_recognition_icon, 0, 0);
    lv_obj_clear_flag(s_recognition_icon, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_recognition_icon, on_recognition_switch, LV_EVENT_CLICKED, NULL);
    /* Keep a 28 px touch target; the visible 22x24 mark matches Wi-Fi. */
    s_recognition_cooldown_fill = lv_obj_create(s_recognition_icon);
    lv_obj_set_pos(s_recognition_cooldown_fill, 6, 5);
    lv_obj_set_size(s_recognition_cooldown_fill, 16, 18);
    lv_obj_set_style_pad_all(s_recognition_cooldown_fill, 0, 0);
    lv_obj_set_style_radius(s_recognition_cooldown_fill, 0, 0);
    set_bg(s_recognition_cooldown_fill, lv_color_hex(0x216981));
    lv_obj_clear_flag(s_recognition_cooldown_fill,
                      LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_recognition_cooldown_fill, LV_OBJ_FLAG_HIDDEN);
    recognition_icon_bar(s_recognition_icon, 5, 4, 6, 2);
    recognition_icon_bar(s_recognition_icon, 5, 4, 2, 6);
    recognition_icon_bar(s_recognition_icon, 18, 4, 6, 2);
    recognition_icon_bar(s_recognition_icon, 22, 4, 2, 6);
    recognition_icon_bar(s_recognition_icon, 5, 22, 6, 2);
    recognition_icon_bar(s_recognition_icon, 5, 18, 2, 6);
    recognition_icon_bar(s_recognition_icon, 18, 22, 6, 2);
    recognition_icon_bar(s_recognition_icon, 22, 18, 2, 6);
    s_recognition_ai_text = lv_label_create(s_recognition_icon);
    lv_label_set_text(s_recognition_ai_text, "AI");
    lv_obj_set_style_text_font(s_recognition_ai_text, product_symbol_font(), 0);
    lv_obj_set_style_text_color(s_recognition_ai_text, lv_color_hex(0x72DEF8), 0);
    lv_obj_align(s_recognition_ai_text, LV_ALIGN_CENTER, 0, 0);
    lv_obj_clear_flag(s_recognition_ai_text,
                      LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
}

static void recognition_result_scroll_done(lv_anim_t *anim)
{
    (void)anim;
    s_recognition_result_finished = true;
    if (s_recognition_result != NULL)
        lv_obj_add_flag(s_recognition_result, LV_OBJ_FLAG_HIDDEN);
}

/* Each new result crosses the clipped viewport twice, then disappears. */
static void set_recognition_result_x(void *object, int32_t x)
{
    lv_obj_set_x((lv_obj_t *)object, (lv_coord_t)x);
}

static void start_recognition_result_scroll(const char *result)
{
    if (s_recognition_result == NULL) return;
    lv_anim_del(s_recognition_result, set_recognition_result_x);
    lv_obj_t *viewport = lv_obj_get_parent(s_recognition_result);
    lv_obj_update_layout(viewport);
    lv_coord_t start = lv_obj_get_content_width(viewport);
    lv_obj_set_x(s_recognition_result, start);
    const lv_font_t *font = product_ui_font();
    lv_coord_t spacing = lv_obj_get_style_text_letter_space(s_recognition_result,
                                                               LV_PART_MAIN);
    lv_coord_t width = lv_txt_get_width(result, strlen(result), font, spacing,
                                        LV_TEXT_FLAG_NONE);
    /* Font metrics and viewport width are physical pixels already. Bypass
     * the logical-grid width wrapper to avoid scaling the text twice on P4. */
    lv_obj_set_style_width(s_recognition_result, width, 0);
    lv_label_set_text(s_recognition_result, result);
    if (!result[0]) { s_recognition_result_finished = true; return; }
    s_recognition_result_finished = false;
    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, s_recognition_result);
    lv_anim_set_exec_cb(&anim, set_recognition_result_x);
    lv_anim_set_values(&anim, start, -width);
    lv_anim_set_time(&anim, 800U + (uint32_t)(start + width) * 1000U / 50U);
    lv_anim_set_repeat_count(&anim, 1);
    lv_anim_set_ready_cb(&anim, recognition_result_scroll_done);
    lv_anim_start(&anim);
}

static void render_home(lv_obj_t *screen)
{
    render_header(screen, "小钛");
    render_recognition_switch(screen);
    if (s_page == PAGE_HOME_CLOCK) {
        s_face = make_label(screen, "--:--", 24, 70, 272, lv_color_hex(0xFFFFFF));
        lv_obj_set_style_text_align(s_face, LV_TEXT_ALIGN_CENTER, 0);
#if LV_FONT_MONTSERRAT_48
        lv_obj_set_style_text_font(s_face, &lv_font_montserrat_48, 0);
#endif
        s_date = make_label(screen, "---- -- --", 85, 121, 150,
                            lv_color_hex(0x91B0BC));
        lv_obj_set_style_text_align(s_date, LV_TEXT_ALIGN_CENTER, 0);
    } else {
        create_expression_face(screen, 50, 38);
    }

    s_state = make_label(screen, "小钛在这儿", 45, 150, 230,
                         lv_color_hex(0xBFE9F3));
    lv_obj_set_style_text_align(s_state, LV_TEXT_ALIGN_CENTER, 0);
    s_recognition_label = make_label(screen, "", 16, 173, 236, lv_color_hex(0xEDFAFF));
    lv_obj_set_height(s_recognition_label, 22);
    lv_obj_set_style_text_align(s_recognition_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_t *result_viewport = lv_obj_create(screen);
    lv_obj_set_pos(result_viewport, 16, 196);
    lv_obj_set_size(result_viewport, 236, 22);
    lv_obj_clear_flag(result_viewport, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_opa(result_viewport, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(result_viewport, 0, 0);
    lv_obj_set_style_pad_all(result_viewport, 0, 0);
    s_recognition_result = make_label(result_viewport, "", 0, 0, 236,
                                      lv_color_hex(0xEDFAFF));
    lv_obj_set_height(s_recognition_result, 22);
    lv_label_set_long_mode(s_recognition_result, LV_LABEL_LONG_CLIP);
    lv_obj_add_flag(s_recognition_result, LV_OBJ_FLAG_HIDDEN);
    lv_label_set_long_mode(s_recognition_label, LV_LABEL_LONG_CLIP);
    lv_obj_add_flag(s_recognition_label, LV_OBJ_FLAG_HIDDEN);
    s_previous_recognition[0] = '\0';
    s_previous_recognition_status[0] = '\0';
    s_recognition_status_until_ms = 0;
    s_recognition_status_visible = false;
    s_recognition_result_finished = true;
    s_subtitle = make_label(screen, "", 16, 177, 236, lv_color_hex(0xEDFAFF));
    /* Dynamic captions and controls use the same complete, selected font. */
    lv_obj_set_style_text_font(s_subtitle, product_ui_font(), 0);
    lv_obj_set_height(s_subtitle, 45);
    lv_label_set_long_mode(s_subtitle, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(s_subtitle, LV_TEXT_ALIGN_CENTER, 0);
    /* HOME_SUBTITLE_TRANSPARENT: subtitles belong to the home canvas. */
    lv_obj_set_style_bg_opa(s_subtitle, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(s_subtitle, 0, 0);
    lv_obj_add_flag(s_subtitle, LV_OBJ_FLAG_HIDDEN);

    s_hint = make_label(screen, "说“你好小钛”或点击 AI 聊天", 38, 145, 244,
                        lv_color_hex(0xDFF7FF));
    lv_obj_set_height(s_hint, 34);
    lv_obj_set_style_text_align(s_hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_bg_color(s_hint, lv_color_hex(0x0A1F28), 0);
    lv_obj_set_style_bg_opa(s_hint, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_hint, 1, 0);
    lv_obj_set_style_border_color(s_hint, lv_color_hex(0x326779), 0);
    lv_obj_set_style_radius(s_hint, 15, 0);
    lv_obj_set_style_pad_top(s_hint, 4, 0);
    if (!s_hint_visible) {
        lv_obj_add_flag(s_hint, LV_OBJ_FLAG_HIDDEN);
    }
    s_activity = make_label(screen, "", 62, 34, 196, lv_color_hex(0x72DEF8));
    lv_obj_set_style_text_align(s_activity, LV_TEXT_ALIGN_CENTER, 0);
    (void)make_label(screen, s_page == PAGE_HOME_FACE ? "●  ○" : "○  ●",
                     135, 218, 55, lv_color_hex(0x8A809F));
    lv_obj_t *indicator = lv_obj_create(screen);
    lv_obj_set_pos(indicator, 128, 218);
    lv_obj_set_size(indicator, 66, 22);
    lv_obj_set_style_bg_opa(indicator, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(indicator, 0, 0);
    lv_obj_add_event_cb(indicator, on_page_indicator, LV_EVENT_CLICKED, NULL);
    (void)make_home_menu_button(screen);
    (void)make_home_wechat_button(screen);

    lv_obj_t *tap = lv_obj_create(screen);
    lv_obj_set_pos(tap, 12, 32);
#if CONFIG_IDF_TARGET_ESP32S3
    /* This overlay is created last: keep it clear of enlarged shortcuts. */
    lv_obj_set_size(tap, 248, 160);
#else
    lv_obj_set_size(tap, 256, 160);
#endif
    lv_obj_set_style_bg_opa(tap, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(tap, 0, 0);
    lv_obj_add_event_cb(tap, on_home_tap, LV_EVENT_CLICKED, NULL);
}

static void render_ai_chat(lv_obj_t *screen)
{
    starter_runtime_status_t runtime = starter_runtime_status_snapshot();
    starter_runtime_product_snapshot_t product =
        starter_runtime_product_snapshot();
    (void)make_header_back_button(screen, ACTION_AI_BACK);
    s_state = make_label(screen,
                         product.ai_start_pending
                             ? "AI 服务启动中"
                             : runtime.state == STARTER_RUNTIME_AI_CONNECTING
                             ? "正在连接 AI" : phase_text(product.ai_phase),
                         52, 10, 154, lv_color_hex(0x72DEF8));
    lv_label_set_long_mode(s_state, LV_LABEL_LONG_DOT);
    lv_obj_set_height(s_state, 22);
    render_header_status(screen);
    s_ai_history_panel = lv_obj_create(screen);
    lv_obj_set_pos(s_ai_history_panel, 10, 40);
    lv_obj_set_size(s_ai_history_panel, 300, 188);
    set_bg(s_ai_history_panel, lv_color_hex(0x102832));
    lv_obj_set_style_radius(s_ai_history_panel, 10, 0);
    lv_obj_set_scroll_dir(s_ai_history_panel, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_ai_history_panel, LV_SCROLLBAR_MODE_AUTO);
    s_ai_history_label = make_label(s_ai_history_panel,
                                    s_ai_history[0] == '\0'
                                        ? "请说，我在听。" : s_ai_history,
                                    4, 4, 266, lv_color_hex(0xFFFFFF));
    lv_obj_set_style_text_font(s_ai_history_label, product_ui_font(), 0);
}

static const uint64_t s_wechat_qr_rows[37] = {
    0x1fd8daaf7fULL,0x1057ecf141ULL,0x175eadfd5dULL,0x1753a3fe5dULL,
    0x175729535dULL,0x1056c09c41ULL,0x1fd555557fULL,0x00045f3800ULL,
    0x1d36e8b3f9ULL,0x0fa7057714ULL,0x1002b9eb5eULL,0x1fc99b0515ULL,
    0x10c5c58ec8ULL,0x133ea9d89cULL,0x1f2a1d8e6aULL,0x1690e869b7ULL,
    0x0cf5668aceULL,0x04f6e2502dULL,0x12690f4043ULL,0x1346ddeb09ULL,
    0x07dd981a58ULL,0x150a82641aULL,0x129aa0c6ffULL,0x17a3150ca4ULL,
    0x081afa6ffcULL,0x03576e3887ULL,0x18b204f24bULL,0x17894d2529ULL,
    0x11f3c8e6d5ULL,0x15142e4b00ULL,0x11578eb37fULL,0x091aa8c741ULL,
    0x19fbbd4b5dULL,0x0c68502f5dULL,0x1905220c5dULL,0x1f7c02d041ULL,
    0x10dd1b777fULL,
};

static void render_wechat_qr(lv_obj_t *screen)
{
    starter_runtime_product_snapshot_t product = starter_runtime_product_snapshot();
    s_wechat_qr_rendered_checked = product.wechat_contacts_checked;
    (void)make_header_back_button(screen, ACTION_HOME);
    render_header(screen, "添加微信联系人");
    if (!product.wechat_contacts_checked) {
        (void)make_label(screen, "正在检查微信联系人…", 52, 104, 216,
                         lv_color_hex(0xDFF7FF));
        return;
    }
    if (s_qr_canvas_buffer == NULL) {
        s_qr_canvas_buffer = heap_caps_calloc(
            QR_CANVAS_SIZE * QR_CANVAS_SIZE, sizeof(*s_qr_canvas_buffer),
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_qr_canvas_buffer != NULL) {
        lv_obj_t *canvas = lv_canvas_create(screen);
        lv_canvas_set_buffer(canvas, s_qr_canvas_buffer, QR_CANVAS_SIZE,
                             QR_CANVAS_SIZE, LV_IMG_CF_TRUE_COLOR);
        lv_canvas_fill_bg(canvas, lv_color_hex(0xFFFFFF), LV_OPA_COVER);
        for (unsigned y = 0; y < 37U; ++y) {
            for (unsigned x = 0; x < 37U; ++x) {
                if ((s_wechat_qr_rows[y] & (1ULL << x)) == 0U) continue;
                for (unsigned dy = 0; dy < 3U; ++dy)
                    for (unsigned dx = 0; dx < 3U; ++dx)
                        lv_canvas_set_px_color(canvas, 12 + x * 3U + dx,
                                              12 + y * 3U + dy,
                                              lv_color_hex(0x000000));
            }
        }
        lv_obj_set_pos(canvas, 92, 38);
#if CONFIG_IDF_TARGET_ESP32P4
        lv_img_set_pivot(canvas, 0, 0);
        lv_img_set_zoom(canvas, (uint16_t)(256 * display_driver_height() / 240));
#endif
    }
    (void)make_label(screen, "微信扫一扫，使用小程序添加", 38, 181, 244,
                     lv_color_hex(0xBFE9F3));
    (void)make_button(screen, "选择联系人", 90, 205, 140, 28, ACTION_CONTACTS);
}

static void on_room_ptt(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_PRESSED) {
        note_interaction();
        (void)starter_runtime_room_ptt(true);
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        (void)starter_runtime_room_ptt(false);
    }
}

/* Update labels and visibility without replacing the pressed PTT object. */
static void refresh_room_controls(const starter_runtime_product_snapshot_t *room)
{
    if (s_room_code_label == NULL) return;
    char line[96];
    (void)snprintf(line, sizeof(line), "房间号  %s%s", room->room_code,
                   room->room_password_set ? "  |  有密码" : "");
    label_set_text_if_changed(s_room_code_label, line);
    (void)snprintf(line, sizeof(line), "在线 %u 人", room->room_online_count);
    label_set_text_if_changed(s_room_online_label, line);
    (void)snprintf(line, sizeof(line), "%s", room->room_message);
    // Keep the message on one scrolling row even if the server sends a newline.
    for (char *p = line; *p != '\0'; ++p) {
        if (*p == '\r' || *p == '\n') *p = ' ';
    }
    label_set_text_if_changed(s_room_status_label, line);
    const unsigned per_page = 3U;
    unsigned pages = room->room_member_count == 0U ? 1U :
        (room->room_member_count + per_page - 1U) / per_page;
    if (s_room_members_page >= pages) s_room_members_page = (uint8_t)(pages - 1U);
    unsigned first = s_room_members_page * per_page;
    for (unsigned row = 0; row < per_page; ++row) {
        unsigned index = first + row;
        bool present = index < room->room_member_count;
        const char *name = row == 0U ? "等待成员同步" : "";
        if (present) {
            name = room->room_members[index].self ? "本机" : room->room_members[index].id;
            label_set_text_if_changed(s_room_member_status_labels[row],
                room->room_members[index].speaking ? "正在说话" : "未发言");
        }
        // LVGL inserts dots into the label buffer. Compare the original ID
        // so long names don't trigger a new layout on every room tick.
        if (strcmp(s_room_member_text[row], name) != 0) {
            (void)snprintf(s_room_member_text[row], sizeof(s_room_member_text[row]), "%s", name);
            label_set_text_if_changed(s_room_member_labels[row], name);
        }
        set_object_visible(s_room_member_labels[row],
            present || (row == 0U && room->room_member_count == 0U));
        set_object_visible(s_room_member_status_labels[row], present);
    }
    bool partial = room->room_online_count > room->room_member_count;
    if (pages > 1U) {
        (void)snprintf(line, sizeof(line), "%u/%u 页",
                      (unsigned)s_room_members_page + 1U, pages);
    } else {
        (void)snprintf(line, sizeof(line), "%s",
                      room->room_member_count == 0U ? "等待成员同步" :
                      partial ? "成员列表同步中" : XIAOTAI_UI_ROOM_ALL_MEMBERS);
    }
    label_set_text_if_changed(s_room_page_label, line);
    if (partial && room->room_member_count > 0U)
        (void)snprintf(line, sizeof(line), "房间成员（显示 %u/%u 人）",
                      room->room_member_count, room->room_online_count);
    else (void)snprintf(line, sizeof(line), "房间成员");
    label_set_text_if_changed(s_room_members_caption, line);
    set_object_visible(s_room_previous_button, pages > 1U);
    set_object_visible(s_room_next_button, pages > 1U);
    if (s_room_members_page == 0U)
        lv_obj_add_state(s_room_previous_button, LV_STATE_DISABLED);
    else lv_obj_clear_state(s_room_previous_button, LV_STATE_DISABLED);
    if ((unsigned)s_room_members_page + 1U >= pages)
        lv_obj_add_state(s_room_next_button, LV_STATE_DISABLED);
    else lv_obj_clear_state(s_room_next_button, LV_STATE_DISABLED);
    bool joined = room->room_phase == STARTER_ROOM_JOINED;
    label_set_text_if_changed(s_room_connecting_label,
        room->room_phase == STARTER_ROOM_ERROR ? "连接失败，请重新进入" :
        room->room_phase == STARTER_ROOM_ASSIGNED ? "房间已保留" : "正在连接…");
    set_button_text(s_room_ptt_button, room->room_ptt ? "松开停止" : "按住说话");
    set_object_visible(s_room_ptt_button, joined);
    set_object_visible(s_room_connecting_label, !joined);
}

static void render_room(lv_obj_t *screen)
{
    starter_runtime_product_snapshot_t room = starter_runtime_product_snapshot();
    (void)make_header_back_button(screen, ACTION_MENU);
    render_header(screen, XIAOTAI_UI_ROOM_TITLE);
    if (room.room_code[0] == '\0' &&
        (room.room_phase == STARTER_ROOM_NONE || room.room_phase == STARTER_ROOM_ERROR)) {
        (void)make_label(screen,
            s_voice_feedback[0] ? s_voice_feedback :
                (room.room_phase == STARTER_ROOM_ERROR ? room.room_message : XIAOTAI_UI_ROOM_EMPTY),
            40, 48, 240, room.room_phase == STARTER_ROOM_ERROR
                              ? lv_color_hex(0xFF9D9D) : lv_color_hex(0xBFE9F3));
        (void)make_label(screen, XIAOTAI_UI_ROOM_HINT, 18, 88, 284, lv_color_hex(0x91B0BC));
        (void)make_button(screen, "无密码创建", 8, 132, 148, 40, ACTION_ROOM_CREATE);
        (void)make_button(screen, "有密码创建", 164, 132, 148, 40,
                          ACTION_ROOM_CREATE_PASSWORD);
        (void)make_button(screen, "加入房间", 8, 184, 304, 48, ACTION_ROOM_JOIN);
        return;
    }
    s_room_code_label = make_label(screen, "", 18, 34, 284, lv_color_hex(0xFFFFFF));
    s_room_online_label = make_label(screen, "", 18, 56, 88, lv_color_hex(0xBFE9F3));
    s_room_status_label = make_label(screen, "", 114, 56, 188, lv_color_hex(0xBFE9F3));
    lv_obj_set_height(s_room_status_label, 22);
    lv_label_set_long_mode(s_room_status_label, LV_LABEL_LONG_SCROLL);
    s_room_members_caption = make_label(screen, "房间成员", 18, 78, 284, lv_color_hex(0xBFE9F3));
    memset(s_room_member_text, 0, sizeof(s_room_member_text));
    for (unsigned row = 0; row < 3U; ++row) {
        const lv_coord_t y = 100 + row * 22;
        s_room_member_labels[row] = make_label(screen, "", 30, y, 182, lv_color_hex(0x91B0BC));
        lv_obj_set_height(s_room_member_labels[row], 22);
        lv_label_set_long_mode(s_room_member_labels[row], LV_LABEL_LONG_DOT);
        s_room_member_status_labels[row] = make_label(screen, "", 220, y, 70,
                                                      lv_color_hex(0x91B0BC));
    }
    s_room_page_label = make_label(screen, "", 90, 167, 140, lv_color_hex(0x91B0BC));
    s_room_previous_button = make_button(screen, "<", 12, 166, 64, 24, ACTION_ROOM_PREVIOUS);
    s_room_next_button = make_button(screen, ">", 244, 166, 64, 24, ACTION_ROOM_NEXT);
    (void)make_button(screen, "退出房间", 8, 194, 148, 44, ACTION_ROOM_LEAVE);
    s_room_ptt_button = make_button(screen, "按住说话", 164, 194, 148, 44, ACTION_ROOM);
    lv_obj_remove_event_cb(s_room_ptt_button, on_action);
    lv_obj_add_event_cb(s_room_ptt_button, on_room_ptt, LV_EVENT_ALL, NULL);
    s_room_connecting_label = make_label(screen, "正在连接…", 164, 194, 148,
                                        lv_color_hex(0x72DEF8));
    refresh_room_controls(&room);
}

static void render_room_leave_confirm(lv_obj_t *screen)
{
    render_header(screen, XIAOTAI_UI_ROOM_TITLE);
    (void)make_label(screen, XIAOTAI_UI_ROOM_LEAVE_QUESTION,
                     24, 58, 272, lv_color_hex(0xFFFFFF));
    (void)make_label(screen, XIAOTAI_UI_ROOM_LEAVE_BODY,
                     24, 102, 272, lv_color_hex(0xBFE9F3));
    (void)make_label(screen, XIAOTAI_UI_ROOM_LEAVE_DETAIL,
                     24, 126, 272, lv_color_hex(0xBFE9F3));
    (void)make_button(screen, "取消", 8, 184, 148, 48, ACTION_ROOM_LEAVE_CANCEL);
    lv_obj_t *confirm = make_button(screen, "退出房间", 164, 184, 148, 48,
                                    ACTION_ROOM_LEAVE_CONFIRM);
    lv_obj_set_style_bg_color(confirm, lv_color_hex(0x963E4B), 0);
    if (s_voice_feedback[0] != '\0')
        (void)make_label(screen, s_voice_feedback, 24, 153, 272, lv_color_hex(0xFF9D9D));
}

static void refresh_room_input_feedback(void)
{
    if (s_room_input_feedback_label == NULL) return;
    const bool has_error = s_voice_feedback[0] != '\0';
    const bool show_hint = s_page == PAGE_ROOM_PASSWORD && !s_room_input_create;
    label_set_text_if_changed(s_room_input_feedback_label,
                              has_error ? s_voice_feedback :
                              show_hint ? XIAOTAI_UI_ROOM_PASSWORD_HINT : "");
    lv_obj_set_style_text_color(s_room_input_feedback_label,
                               lv_color_hex(has_error ? 0xFF9D9D : 0xB8D4E0), 0);
    lv_obj_set_style_text_align(s_room_input_feedback_label,
                               has_error ? LV_TEXT_ALIGN_LEFT : LV_TEXT_ALIGN_CENTER, 0);
    set_object_visible(s_room_input_feedback_label, has_error || show_hint);
}

static void render_room_input(lv_obj_t *screen)
{
    bool code = s_page == PAGE_ROOM_CODE;
    (void)make_header_back_button(screen, ACTION_ROOM);
    render_header(screen, code ? "输入 6 位房间号" :
                              (s_room_input_create ? "设置 4 位密码" : "输入房间密码"));
    char shown[16] = "";
    size_t used = strlen(s_room_input);
    if (code) (void)snprintf(shown, sizeof(shown), "%s", s_room_input);
    else { for (size_t i = 0; i < used; ++i) shown[i] = '*'; }
    lv_obj_t *value = make_label(screen, shown[0] ? shown : "-", 80, 34, 160,
                                 lv_color_hex(0xFFFFFF));
    lv_obj_set_style_text_align(value, LV_TEXT_ALIGN_CENTER, 0);
    static const char *digits[10] = {"0","1","2","3","4","5","6","7","8","9"};
#if CONFIG_IDF_TARGET_ESP32S3
    const int key_x = 14, key_y = 59, step_x = 98, step_y = 40;
    const int key_w = 92, key_h = 36;
    const int hint_y = 218;
#else
    const int key_x = 58, key_y = 61, step_x = 70, step_y = 42;
    const int key_w = 62, key_h = 34;
    const int hint_y = 223;
#endif
    for (unsigned i = 1; i <= 9U; ++i) {
        unsigned col = (i - 1U) % 3U, row = (i - 1U) / 3U;
        (void)make_button(screen, digits[i], key_x + col * step_x, key_y + row * step_y,
                          key_w, key_h, (product_action_t)(ACTION_ROOM_DIGIT_BASE + i));
    }
    (void)make_button(screen, "删除", key_x, key_y + 3 * step_y,
                      key_w, key_h, ACTION_ROOM_INPUT_DELETE);
    (void)make_button(screen, "0", key_x + step_x, key_y + 3 * step_y,
                      key_w, key_h, ACTION_ROOM_DIGIT_BASE);
    (void)make_button(screen, "确定", key_x + 2 * step_x, key_y + 3 * step_y,
                      key_w, key_h, ACTION_ROOM_INPUT_SUBMIT);
    s_room_input_feedback_label = make_label(screen, "", 24, hint_y, 272,
                                             lv_color_hex(0xB8D4E0));
    refresh_room_input_feedback();
}

#if defined(CONFIG_STARTER_SCRIPT_APP) || defined(CONFIG_STARTER_LUA_APP)
#include "starter_script_page.inc"
#endif
#ifdef CONFIG_STARTER_AQUARIUM
#include "starter_aquarium_ui.inc"
#endif

static void render_menu(lv_obj_t *screen)
{
    (void)make_header_back_button(screen, ACTION_HOME);
    render_header(screen, "功能菜单");
    (void)make_menu_button(screen, "AI 聊天", 18, 42, 132, 42, ACTION_AI);
    (void)make_menu_button(screen, "通讯录", 170, 42, 132, 42, ACTION_CONTACTS);
    (void)make_menu_button(screen, "多人对讲", 18, 94, 132, 42, ACTION_ROOM);
    (void)make_menu_button(screen, "表情包", 170, 94, 132, 42, ACTION_EMOJIS);
    (void)make_menu_button(screen, "设备设置", 18, 146, 132, 42, ACTION_SETTINGS);
    (void)make_menu_button(screen, "运行状态", 170, 146, 132, 42, ACTION_DIAGNOSTICS);
#ifdef CONFIG_STARTER_AQUARIUM
    (void)make_menu_button(screen,"鱼缸",18,195,284,32,ACTION_AQUARIUM);
#endif
}

static void render_contacts(lv_obj_t *screen)
{
    starter_runtime_product_snapshot_t product =
        starter_runtime_product_snapshot();
    memcpy(s_displayed_contacts, product.contacts, sizeof(s_displayed_contacts));
    s_displayed_contact_count = product.contact_count;
    (void)make_header_back_button(screen, ACTION_MENU);
    render_header(screen, "联系人 | 仅语音");
    uint8_t page_count = product.contact_count == 0U ? 1U :
        (uint8_t)((product.contact_count + CONTACTS_PER_PAGE - 1U) /
                  CONTACTS_PER_PAGE);
    if (s_contacts_page >= page_count) s_contacts_page = page_count - 1U;
    uint8_t first = (uint8_t)(s_contacts_page * CONTACTS_PER_PAGE);
    uint8_t last = (uint8_t)(first + CONTACTS_PER_PAGE);
    if (last > product.contact_count) last = product.contact_count;
    /* Manual pagination: rows belong directly to the page. A themed list
     * container adds padding/borders and clips the third row on compact UI. */
    if (product.contact_count == 0U) {
        (void)make_label(screen, "暂无联系人\n绑定设备或完成微信授权后重新进入",
                         24, 66, 272, lv_color_hex(0xABC0C9));
    }
    for (uint8_t i = first; i < last; ++i) {
        const starter_product_contact_t *contact = &product.contacts[i];
        lv_obj_t *row = make_button(screen, "", 16,
                                    (lv_coord_t)(40 + (i - first) * 43),
                                    288, 37,
                                    (product_action_t)(ACTION_CONTACT_BASE + i));
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_t *source_icon = lv_obj_create(row);
        lv_obj_set_pos(source_icon, 10, 8);
        lv_obj_set_size(source_icon, 20, 20);
        lv_obj_set_style_pad_all(source_icon, 0, 0);
        lv_obj_set_style_border_width(source_icon, 0, 0);
        set_bg(source_icon, contact->source == STARTER_CONTACT_WECHAT
                              ? lv_color_hex(0x55C98A) : lv_color_hex(0x72DEF8));
        lv_obj_set_style_radius(source_icon,
                                contact->source == STARTER_CONTACT_WECHAT
                                    ? 6 : 6, 0);
        lv_obj_clear_flag(source_icon, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        if (contact->source == STARTER_CONTACT_WECHAT) {
            /* Green double speech bubbles: compact WeChat source mark. */
            for (uint8_t bubble = 0; bubble < 2U; ++bubble) {
                lv_obj_t *mark = lv_obj_create(source_icon);
                lv_obj_set_size(mark, bubble == 0U ? 10 : 8, bubble == 0U ? 8 : 7);
                lv_obj_set_pos(mark, bubble == 0U ? 3 : 9, bubble == 0U ? 4 : 9);
                set_bg(mark, lv_color_hex(0xFFFFFF));
                lv_obj_set_style_radius(mark, LV_RADIUS_CIRCLE, 0);
                lv_obj_clear_flag(mark, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
            }
        } else {
            /* Same robot mark used in the home header. */
            for (uint8_t eye_index = 0; eye_index < 2U; ++eye_index) {
                lv_obj_t *eye = lv_obj_create(source_icon);
                lv_obj_set_pos(eye, (lv_coord_t)(4 + eye_index * 9), 7);
                lv_obj_set_size(eye, 3, 5);
                set_bg(eye, lv_color_hex(0x07151C));
                lv_obj_set_style_radius(eye, LV_RADIUS_CIRCLE, 0);
                lv_obj_clear_flag(eye, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
            }
        }
        lv_obj_t *name = lv_label_create(row);
        lv_label_set_text(name, contact->name);
        lv_obj_set_style_text_font(name, product_ui_font(), 0);
        lv_obj_set_style_text_color(name, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_pos(name, 42, 7);
        lv_obj_set_width(name, 190);
        lv_obj_set_height(name, 22);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        if (contact->source != STARTER_CONTACT_WECHAT) {
            lv_obj_t *status = lv_obj_create(row);
            lv_obj_set_pos(status, 258, 14);
            lv_obj_set_size(status, 8, 8);
            set_bg(status, contact->online ? lv_color_hex(0x55D88A)
                                           : lv_color_hex(0x71808A));
            lv_obj_set_style_radius(status, LV_RADIUS_CIRCLE, 0);
            lv_obj_clear_flag(status, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        }
    }
    char page[12];
    (void)snprintf(page, sizeof(page), "%u/%u",
                   (unsigned)s_contacts_page + 1U, (unsigned)page_count);
    lv_obj_t *previous = make_button(screen, "上一页", 34, 180, 82, 36,
                                     ACTION_CONTACTS_PREVIOUS);
    if (s_contacts_page == 0U) lv_obj_add_state(previous, LV_STATE_DISABLED);
    lv_obj_t *page_label = make_label(screen, page, 130, 187, 60,
                                      lv_color_hex(0xBFE9F3));
    lv_obj_set_style_text_align(page_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_t *next = make_button(screen, "下一页", 204, 180, 82, 36,
                                 ACTION_CONTACTS_NEXT);
    if ((uint8_t)(s_contacts_page + 1U) >= page_count) {
        lv_obj_add_state(next, LV_STATE_DISABLED);
    }
}

#if !CONFIG_IDF_TARGET_ESP32P4
static bool s_contact_video_visible;

static bool contact_video_available(void)
{
    return s_selected_target.source == STARTER_CONTACT_WECHAT &&
           starter_media_camera_available();
}
#endif

static void render_contact_detail(lv_obj_t *screen)
{
    (void)make_header_back_button(screen, ACTION_CONTACTS_BACK);
    render_header(screen, "联系人详情");
    const starter_product_contact_t *contact = &s_selected_target;
    starter_runtime_product_snapshot_t product = starter_runtime_product_snapshot();
#if !CONFIG_IDF_TARGET_ESP32P4
    s_contact_video_visible = contact_video_available();
#endif
    bool available = false;
    for (uint8_t i = 0; i < product.contact_count; ++i) {
        const starter_product_contact_t *current = &product.contacts[i];
        if (current->source == contact->source && strcmp(current->id, contact->id) == 0 &&
            strcmp(current->wx_app_id, contact->wx_app_id) == 0 &&
            strcmp(current->wx_model_id, contact->wx_model_id) == 0) {
            available = true;
            break;
        }
    }
    if (!available) {
        (void)make_label(screen, "联系人已更新，请返回重试", 48, 88, 224,
                         lv_color_hex(0xABC0C9));
        return;
    }
    lv_obj_t *name = make_label(screen, contact->name, 35, 55, 250,
                                lv_color_hex(0xFFFFFF));
    lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_CENTER, 0);
    const char *source = contact->source == STARTER_CONTACT_WECHAT
                             ? "来源：微信" : "来源：智能设备";
    lv_obj_t *source_label = make_label(screen, source, 55, 88, 210,
                                        lv_color_hex(0x72DEF8));
    lv_obj_set_style_text_align(source_label, LV_TEXT_ALIGN_CENTER, 0);
#if !CONFIG_IDF_TARGET_ESP32P4
    if (!s_contact_video_visible) {
        (void)make_button(screen, "语音通话", 50, 125, 220, 48, ACTION_VOICE_CALL);
        return;
    }
#endif
    (void)make_button(screen, "语音通话", 18, 125, 132, 48, ACTION_VOICE_CALL);
    (void)make_button(screen, "视频通话", 170, 125, 132, 48, ACTION_VIDEO_CALL);
}

static void render_call(lv_obj_t *screen)
{
    starter_runtime_status_t runtime = starter_runtime_status_snapshot();
    starter_runtime_product_snapshot_t product =
        starter_runtime_product_snapshot();
    /* CALL_PERSISTENT_CONTROLS: all three call modes share one object tree.
     * Accepting must not delete/recreate the page while TiRTC switches media
     * ownership, otherwise a slow LVGL flush can look like a call exit. */
    render_header(screen, "通话");
    s_call_peer_label = make_label(screen, "未知联系人", 35, 66, 250,
                                   lv_color_hex(0xFFFFFF));
    lv_obj_set_style_text_align(s_call_peer_label, LV_TEXT_ALIGN_CENTER, 0);
    s_call_status_label = make_label(screen, "语音通话中", 90, 104, 140,
                                      lv_color_hex(0x72DEF8));
    lv_obj_set_style_text_align(s_call_status_label, LV_TEXT_ALIGN_CENTER, 0);
    s_call_accept_button = make_button(screen, "接听", 35, 164, 110, 50,
                                       ACTION_CALL_ACCEPT);
    lv_obj_set_style_bg_color(s_call_accept_button, lv_color_hex(0x2D8A62), 0);
    s_call_reject_button = make_button(screen, "拒绝", 175, 164, 110, 50,
                                       ACTION_CALL_REJECT);
    lv_obj_set_style_bg_color(s_call_reject_button, lv_color_hex(0xB64252), 0);
    s_call_mute_button = make_button(screen, "麦克风已开", 48, 161, 116, 62,
                                     ACTION_CALL_MUTE);
    lv_obj_set_style_radius(s_call_mute_button, LV_RADIUS_CIRCLE, 0);
    s_call_hangup_button = make_button(screen, "挂断", 176, 161, 62, 62,
                                       ACTION_CALL_HANGUP);
    lv_obj_set_style_bg_color(s_call_hangup_button, lv_color_hex(0xB64252), 0);
    lv_obj_set_style_radius(s_call_hangup_button, LV_RADIUS_CIRCLE, 0);
#if CONFIG_IDF_TARGET_ESP32P4
    s_call_camera_button = make_button(screen, "摄像头已开", 116, 184, 88, 42,
                                       ACTION_CALL_CAMERA);
    s_call_rotate_button = lv_btn_create(screen);
    product_set_physical_pos(
        s_call_rotate_button,
        product_x(320) - PRODUCT_CALL_ROTATE_RIGHT_PX -
            PRODUCT_CALL_ROTATE_SIZE_PX,
        PRODUCT_CALL_ROTATE_TOP_PX);
    product_set_physical_size(s_call_rotate_button,
                              PRODUCT_CALL_ROTATE_SIZE_PX,
                              PRODUCT_CALL_ROTATE_SIZE_PX);
    lv_obj_set_style_radius(s_call_rotate_button, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_all(s_call_rotate_button, 0, 0);
    lv_obj_set_style_bg_color(s_call_rotate_button, lv_color_hex(0x17313D), 0);
    lv_obj_set_style_bg_opa(s_call_rotate_button, LV_OPA_80, 0);
    lv_obj_set_style_border_width(s_call_rotate_button, 1, 0);
    lv_obj_set_style_border_color(s_call_rotate_button,
                                  lv_color_hex(0x72DEF8), 0);
    lv_obj_set_style_border_opa(s_call_rotate_button, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_call_rotate_button, lv_color_hex(0x205064),
                              LV_STATE_PRESSED);
    lv_obj_add_event_cb(s_call_rotate_button, on_action, LV_EVENT_CLICKED,
                        (void *)(uintptr_t)ACTION_CALL_ROTATE);
    lv_obj_t *rotate_icon = lv_label_create(s_call_rotate_button);
    lv_label_set_text(rotate_icon, LV_SYMBOL_REFRESH);
    lv_obj_set_style_text_font(rotate_icon, product_symbol_font(), 0);
    lv_obj_set_style_text_color(rotate_icon, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(rotate_icon);
    lv_obj_clear_flag(rotate_icon, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    s_call_rotation_hint_label = make_label(screen, "", 75, 40, 170,
                                             lv_color_hex(0xFFFFFF));
    lv_obj_set_style_text_align(s_call_rotation_hint_label,
                                LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_add_flag(s_call_rotation_hint_label, LV_OBJ_FLAG_HIDDEN);
    s_call_rotation_hint = 0U;
    s_call_rotation_hint_hide_ms = 0;
#endif
    refresh_call_controls(runtime, &product);
}

static void refresh_call_controls(starter_runtime_status_t runtime,
                                  const starter_runtime_product_snapshot_t *product)
{
    if (s_page != PAGE_CALL || product == NULL || s_header_title == NULL) {
        return;
    }
#if CONFIG_IDF_TARGET_ESP32P4
    const char *source = product->call_video
        ? (product->call_wechat ? "微信视频" : "设备视频")
        : (product->call_wechat ? "微信语音" : "设备语音");
#else
    const char *source = product->call_video ? "微信视频" :
                         (product->call_wechat ? "微信语音" : "设备语音");
#endif
    const char *status = product->call_incoming
                             ? "来电"
                             : (runtime.state == STARTER_RUNTIME_CALL_CONNECTING
                                    ? "正在连接…" : "通话中");
    char title[48];
    (void)snprintf(title, sizeof(title), "%s %s", source, status);
    lv_label_set_text(s_header_title, title);
    if (s_call_peer_label != NULL) {
        lv_label_set_text(s_call_peer_label,
                          product->call_peer[0] == '\0'
                              ? "未知联系人" : product->call_peer);
    }
    bool incoming = product->call_incoming;
    bool active = runtime.state == STARTER_RUNTIME_CALL_ACTIVE;
    if (s_call_status_label != NULL) {
#if CONFIG_IDF_TARGET_ESP32P4
        label_set_text_if_changed(s_call_status_label, incoming ? "来电" :
                          (runtime.state == STARTER_RUNTIME_CALL_CONNECTING
                               ? "正在建立通话" :
                           (product->call_video && !product->call_camera_enabled
                               ? "本端摄像头已关闭" : "通话中")));
#else
        lv_label_set_text(s_call_status_label,
                          incoming ? (product->call_video ? "视频来电" : "语音来电") :
                          (runtime.state == STARTER_RUNTIME_CALL_CONNECTING
                               ? "正在建立通话" :
                               (product->call_video ? "视频通话中" : "语音通话中")));
#endif
    }
    set_object_visible(s_call_accept_button, incoming);
    set_object_visible(s_call_reject_button, incoming);
    set_object_visible(s_call_mute_button, active);
    set_object_visible(s_call_hangup_button, !incoming);
#if CONFIG_IDF_TARGET_ESP32P4
    set_object_visible(s_call_camera_button, active && product->call_video);
    bool rotate_visible = active && product->call_video && !product->call_wechat;
    set_object_visible(s_call_rotate_button, rotate_visible);
    ESP_LOGI(TAG,
             "device-call rotate control visible=%d active=%d video=%d wechat=%d",
             rotate_visible ? 1 : 0,
             active ? 1 : 0,
             product->call_video ? 1 : 0,
             product->call_wechat ? 1 : 0);
    if (active && product->call_video)
        set_button_text(s_call_camera_button,
                        product->call_camera_enabled ? "摄像头已开" : "摄像头已关");
#endif
    if (active) {
        set_button_text(s_call_mute_button,
                        product->call_microphone_muted ? "麦克风已关" : "麦克风已开");
        set_button_text(s_call_hangup_button, "挂断");
        lv_obj_set_pos(s_call_mute_button, 48, 161);
        lv_obj_set_size(s_call_mute_button, 116, 62);
        lv_obj_set_pos(s_call_hangup_button, 176, 161);
        lv_obj_set_size(s_call_hangup_button, 62, 62);
#if CONFIG_IDF_TARGET_ESP32P4
        if (product->call_video) {
            set_button_text(s_call_mute_button,
                product->call_microphone_muted ? "麦克风已关" : "麦克风已开");
            lv_obj_set_pos(s_call_mute_button, 12, 184);
            lv_obj_set_size(s_call_mute_button, 88, 42);
            lv_obj_set_pos(s_call_hangup_button, 220, 184);
            lv_obj_set_size(s_call_hangup_button, 88, 42);
        }
#endif
    } else if (!incoming) {
        set_button_text(s_call_hangup_button, "取消");
        lv_obj_set_pos(s_call_hangup_button, 129, 158);
        lv_obj_set_size(s_call_hangup_button, 62, 62);
    }
}

static void render_call_result(lv_obj_t *screen)
{
    render_header(screen, "通话结果");
    lv_obj_t *result = make_label(screen,
                                  s_call_result[0] == '\0'
                                      ? "通话已结束" : s_call_result,
                                  40, 88, 240, lv_color_hex(0xFFFFFF));
    lv_obj_set_style_text_align(result, LV_TEXT_ALIGN_CENTER, 0);
    (void)make_label(screen, "即将返回首页", 95, 132, 130,
                     lv_color_hex(0x72DEF8));
}

static void render_emojis(lv_obj_t *screen)
{
    (void)make_header_back_button(screen, ACTION_MENU);
    render_header(screen, "表情包 21");
    lv_obj_t *grid = lv_obj_create(screen);
    lv_obj_set_pos(grid, 10, 38);
    lv_obj_set_size(grid, 300, 190);
    set_bg(grid, lv_color_hex(0x102832));
    lv_obj_set_style_radius(grid, 10, 0);
    lv_obj_set_style_pad_all(grid, 4, 0);
    lv_obj_set_scroll_dir(grid, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(grid, LV_SCROLLBAR_MODE_AUTO);
    for (uint8_t i = 0;
         i < sizeof(s_emoji_names) / sizeof(s_emoji_names[0]);
         ++i) {
        lv_coord_t column = (lv_coord_t)(i % 3U);
        lv_coord_t row = (lv_coord_t)(i / 3U);
        lv_obj_t *button = make_button(
            grid, s_emoji_names[i], (lv_coord_t)(2 + column * 94),
            (lv_coord_t)(2 + row * 44), 88, 38,
            (product_action_t)(ACTION_EMOJI_BASE + i));
        if (i == s_preferences.emoji_index) {
            lv_obj_set_style_border_width(button, 2, 0);
            lv_obj_set_style_border_color(button, lv_color_hex(0x72DEF8), 0);
        }
    }
}

static void render_emoji_preview(lv_obj_t *screen)
{
    (void)make_header_back_button(screen, ACTION_EMOJIS);
    render_header(screen, s_emoji_names[s_preview_emoji]);
    create_expression_face(screen, 50, 46);
    apply_expression(s_emoji_keys[s_preview_emoji], STARTER_AI_UI_IDLE, 1U);
    (void)make_button(screen, "应用到主页", 89, 174, 142, 44,
                      ACTION_EMOJI_APPLY);
}

static void render_settings(lv_obj_t *screen)
{
    char volume[48];
    char speaker[48];
    char microphone[48];
    (void)snprintf(volume, sizeof(volume), XIAOTAI_UI_VOLUME "  %u / 10", s_preferences.volume);
    (void)snprintf(speaker, sizeof(speaker), "扬声器：%s",
                   s_preferences.speaker_muted ? "已关闭" : "已开启");
    (void)snprintf(microphone, sizeof(microphone), "麦克风：%s",
                   s_preferences.microphone_muted ? "已关闭" : "已开启");
    (void)make_header_back_button(screen, ACTION_MENU);
    bool failed = atomic_load(&s_preferences_save_status) == PREFERENCES_FAILED;
    render_header(screen, failed ? "" : "设备设置");
    if (failed) (void)make_button(screen, XIAOTAI_UI_SAVE_RETRY, 50, 2, 158, 32,
                                 ACTION_PREFERENCES_RETRY);
    s_settings_volume = make_settings_stepper(
        screen, volume, 40, ACTION_VOLUME_DOWN, ACTION_VOLUME_UP);
    s_settings_speaker = make_button(screen, speaker, 8, 124, 148, 30,
                                     ACTION_SPEAKER_MUTE);
    s_settings_microphone = make_button(screen, microphone, 164, 124, 148, 30,
                                        ACTION_MIC_MUTE);
    char sleep_text[48];
    (void)snprintf(sleep_text, sizeof(sleep_text), "自动息屏  %s",
                   s_sleep_names[s_preferences.sleep_index]);
    char sensitivity[48];
    (void)snprintf(sensitivity, sizeof(sensitivity), XIAOTAI_UI_SENSITIVITY "  %u / 5",
                   s_preferences.microphone_sensitivity);
    s_settings_microphone_sensitivity = make_settings_stepper(
        screen, sensitivity, 82,
        ACTION_MIC_SENSITIVITY_DOWN, ACTION_MIC_SENSITIVITY_UP);
    s_settings_sleep = make_button(screen, sleep_text, 8, 160, 148, 30,
                                   ACTION_SLEEP);
    (void)make_button(screen, "网络信息", 8, 196, 148, 30, ACTION_NETWORK);
    char acknowledgement[48];
    (void)snprintf(acknowledgement, sizeof(acknowledgement), "回应声：%s",
                   s_preferences.acknowledgement_male ? "男声" : "女声");
    s_settings_acknowledgement = make_button(screen, acknowledgement, 164, 160, 148, 30,
                                              ACTION_ACK_VOICE);
    (void)make_button(screen, "重置设备", 164, 196, 148, 30,
                      ACTION_FACTORY_RESET);
}

static void render_factory_reset_confirmation(lv_obj_t *screen)
{
    factory_reset_status_t status =
        (factory_reset_status_t)atomic_load(&s_factory_reset_status);
    s_rendered_factory_reset_status = status;
    (void)make_header_back_button(screen, ACTION_FACTORY_RESET_CANCEL);
    render_header(screen, "重置设备");

    s_factory_reset_status_label = make_label(
        screen,
        status == FACTORY_RESET_RUNNING
            ? "正在清除用户数据，完成后设备将重启…"
            : status == FACTORY_RESET_FAILED
                  ? "重置失败，数据未能完整清除，请重试。"
                  : "将清除 Wi-Fi、设备 ID、设备密钥和本机设置。\n固件、OTA 与硬件校准不会被清除。",
        28,
        62,
        264,
        status == FACTORY_RESET_FAILED ? lv_color_hex(0xFF9D9D)
                                       : lv_color_hex(0xFFFFFF));
    lv_obj_set_style_text_align(s_factory_reset_status_label,
                                LV_TEXT_ALIGN_CENTER,
                                0);

    if (status != FACTORY_RESET_RUNNING) {
        (void)make_button(screen, "取消", 38, 174, 108, 42,
                          ACTION_FACTORY_RESET_CANCEL);
        (void)make_button(screen, "确认重置", 174, 174, 108, 42,
                          ACTION_FACTORY_RESET_CONFIRM);
    }
}

static void refresh_diagnostics(int64_t now)
{
    if (s_page != PAGE_DIAGNOSTICS || s_diagnostics_label == NULL) return;
    /* UI-task-owned scratch; no large stack frame or background sampling task. */
    static EXT_RAM_BSS_ATTR char text[1400];
    static starter_runtime_diagnostics_t events;
    static uint32_t previous_sent, previous_received, previous_dropped;
    static int64_t sampled_ms;
    starter_runtime_status_t runtime = starter_runtime_status();
    starter_media_status_t media = starter_media_status();
    starter_voice_status_t voice = starter_voice_status();
    text[0] = '\0';
    if (s_diagnostics_tab == 0) {
        const uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
        int8_t rssi = 0;
        bool has_rssi = wifi_manager_signal_dbm(&rssi);
        char signal[24];
        if (has_rssi) (void)snprintf(signal, sizeof(signal), "%d dBm", (int)rssi);
        else (void)snprintf(signal, sizeof(signal), "不可用");
        (void)snprintf(text, sizeof(text),
            "版本 %s\n运行 %llu s  会话 %lu / %lu\n状态 %s\n"
            "内存 KiB: 可用 / 最低 / 最大块\n"
            "RAM   %u / %u / %u\nPSRAM %u / %u / %u\n"
            "会话栈最低剩余 %lu B\n"
            "WiFi %s  RSSI %s\nAPI %s  MQTT %s\n"
            "TiRTC 发送缓冲 %u B\n最后错误 %d",
            esp_app_get_description()->version, (unsigned long long)(now / 1000),
            (unsigned long)runtime.session_generation, (unsigned long)runtime.connection_generation,
            starter_runtime_state_name(runtime.state),
            (unsigned)(heap_caps_get_free_size(internal) / 1024),
            (unsigned)(heap_caps_get_minimum_free_size(internal) / 1024),
            (unsigned)(heap_caps_get_largest_free_block(internal) / 1024),
            (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
            (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM) / 1024),
            (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024),
            (unsigned long)runtime.stack_high_water_bytes,
            wifi_manager_connected() ? "在线" : "离线", signal,
            platform_client_ready() ? "在线" : "离线",
            platform_client_mqtt_connected() ? "在线" : "离线",
            (unsigned)starter_tirtc_send_buffer_used(), runtime.last_error);
    } else if (s_diagnostics_tab == 1) {
        const char *reason = !voice.ready ? "唤醒未就绪" :
            media.microphone_muted ? "已闭麦" :
            runtime.state != STARTER_RUNTIME_WAITING ? "会话占用" :
            !voice.listening ? "启动或切换中" : "监听中";
        starter_media_preroll_status_t cache = {0};
        bool cache_valid = starter_media_preroll_status(&cache);
        char cache_text[128];
        if (cache_valid) {
            (void)snprintf(cache_text, sizeof(cache_text),
                "缓存 %s %lu ms\n所有权 %u 已绑定 %u 失效 %u",
                cache.owned ? "待发送" : "待机预录", (unsigned long)cache.buffered_ms,
                cache.owned, cache.bound, cache.failed);
        } else {
            (void)snprintf(cache_text, sizeof(cache_text), "缓存采样忙，等待下次刷新");
        }
        uint32_t dt = sampled_ms == 0 || s_diagnostics_due_ms == 0 ? 0 : (uint32_t)(now - sampled_ms);
        (void)snprintf(text, sizeof(text),
            "唤醒 %s\n阈值 %u.%03u  %s\n"
            "检测 %lu 送帧 %lu\n丢帧 %lu 过期 %lu 重置 %lu\n"
            "结果时龄 %lu ms 检测最高 %lu us\n"
            "音频 TX/RX/丢弃 累计\n%lu / %lu / %lu\n"
            "最近 %lu ms 增量 %lu / %lu / %lu\n"
            "播放 %lu 解码错 %lu 写错 %lu\n"
            "AEC 最高 %lu us 超时 %lu 错误 %lu\n"
            "%s\n"
            "麦克风静音 %u 扬声器静音 %u",
            reason, voice.threshold_milli / 1000, voice.threshold_milli % 1000,
            "AEC clean",
            (unsigned long)voice.detections, (unsigned long)voice.fed,
            (unsigned long)voice.dropped, (unsigned long)voice.stale, (unsigned long)voice.resets,
            (unsigned long)voice.max_age_ms, (unsigned long)voice.max_detect_us,
            (unsigned long)media.audio_sent, (unsigned long)media.audio_received,
            (unsigned long)media.audio_dropped, (unsigned long)dt,
            (unsigned long)(dt ? media.audio_sent - previous_sent : 0),
            (unsigned long)(dt ? media.audio_received - previous_received : 0),
            (unsigned long)(dt ? media.audio_dropped - previous_dropped : 0),
            (unsigned long)media.audio_played, (unsigned long)media.audio_decode_failed,
            (unsigned long)media.audio_write_failed, (unsigned long)media.aec_max_process_us,
            (unsigned long)media.aec_deadline_misses, (unsigned long)media.aec_errors,
            cache_text,
            media.microphone_muted, media.speaker_muted);
    } else {
        starter_runtime_diagnostics(&events);
        size_t used = (size_t)snprintf(text, sizeof(text), "最近事件（最多 8 条）\n时间 / 会话 / 事件 / 数值\n");
        for (unsigned i = 0; i < events.count && used < sizeof(text); ++i) {
            const starter_diagnostic_event_t *event = &events.events[i];
            int written = snprintf(text + used, sizeof(text) - used,
                "%lu.%03lu s / #%lu\n%s : %d\n",
                (unsigned long)(event->at_ms / 1000), (unsigned long)(event->at_ms % 1000),
                (unsigned long)event->session, event->label, event->value);
            if (written < 0 || (size_t)written >= sizeof(text) - used) break;
            used += (size_t)written;
        }
        if (events.count == 0) (void)snprintf(text + used, sizeof(text) - used, "暂无事件");
    }
    previous_sent = media.audio_sent;
    previous_received = media.audio_received;
    previous_dropped = media.audio_dropped;
    sampled_ms = now;
    if (strcmp(text, s_diagnostics_text) != 0) {
        (void)snprintf(s_diagnostics_text, sizeof(s_diagnostics_text), "%s", text);
        lv_label_set_text(s_diagnostics_label, s_diagnostics_text);
    }
    s_diagnostics_due_ms = now + 1000;
}

static void render_diagnostics(lv_obj_t *screen)
{
    (void)make_header_back_button(screen, ACTION_MENU);
    render_header(screen, "运行状态");
#if CONFIG_IDF_TARGET_ESP32S3
    const int tabs_y = 40; /* Clear the enlarged back target, including tolerance. */
#else
    const int tabs_y = 36;
#endif
    (void)make_button(screen, "资源", 14, tabs_y, 90, 32, ACTION_DIAG_SYSTEM);
    (void)make_button(screen, "音频", 115, tabs_y, 90, 32, ACTION_DIAG_AUDIO);
    (void)make_button(screen, "事件", 216, tabs_y, 90, 32, ACTION_DIAG_EVENTS);
    lv_obj_t *panel = lv_obj_create(screen);
    s_diagnostics_panel = panel;
    lv_obj_set_pos(panel, 8, 74);
    lv_obj_set_size(panel, 304, 154);
    lv_obj_set_style_pad_all(panel, 4, 0);
    lv_obj_set_scroll_dir(panel, LV_DIR_VER);
    set_bg(panel, lv_color_hex(HOME_BACKGROUND_COLOR));
    s_diagnostics_label = make_label(panel, "", 0, 0, 280, lv_color_hex(0xFFFFFF));
    refresh_diagnostics(esp_timer_get_time() / 1000);
}

static void render_network(lv_obj_t *screen)
{
    (void)make_header_back_button(screen, ACTION_NETWORK_BACK);
    render_header(screen, wifi_manager_provisioning() ? "配置网络" : "网络信息");
    if (wifi_manager_connected()) {
        wifi_config_t config = {0};
        uint8_t mac[6] = {0};
        esp_netif_ip_info_t ip = {0};
        (void)esp_wifi_get_config(WIFI_IF_STA, &config);
        (void)esp_wifi_get_mac(WIFI_IF_STA, mac);
        esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        if (netif != NULL) (void)esp_netif_get_ip_info(netif, &ip);
        int8_t rssi = 0;
        (void)wifi_manager_signal_dbm(&rssi);
        char device_id[65] = {0};
        starter_runtime_copy_device_id(device_id, sizeof(device_id));
        char details[400];
        (void)snprintf(details, sizeof(details),
                       "设备ID  %s\nSSID  %s\nMAC   %02X:%02X:%02X:%02X:%02X:%02X\n"
                       "IP    " IPSTR "\n信号  %d dBm\n服务  %s / MQTT %s",
                       device_id,
                       (char *)config.sta.ssid,
                       mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
                       IP2STR(&ip.ip), (int)rssi,
                       platform_client_ready() ? "已连接" : "未连接",
                       platform_client_mqtt_connected() ? "已连接" : "未连接");
        (void)make_label(screen, details, 18, 42, 284, lv_color_hex(0xFFFFFF));
    } else if (wifi_manager_provisioning()) {
        char details[384];
        (void)snprintf(details, sizeof(details),
                       "让设备连接家庭 Wi-Fi\n"
                       "1. 手机连接设备热点\n%s（无需密码）\n"
                       "提示“无互联网”是正常的\n"
                       "2. 选择家庭 Wi-Fi 并输入密码\n"
                       "没自动弹出？请访问 %s",
                       wifi_manager_provisioning_ssid(),
                       wifi_manager_provisioning_url());
        (void)make_label(screen, details, 18, 36, 284, lv_color_hex(0xFFFFFF));
    } else {
        (void)make_label(screen, "正在连接网络…", 70, 88, 180,
                         lv_color_hex(0xABC0C9));
    }
}

typedef struct {
    lv_draw_ctx_t *draw;
    lv_area_t area;
    lv_draw_rect_dsc_t style;
} binding_code_draw_t;

static void binding_code_fill(void *context, int x, int y, int w, int h)
{
    binding_code_draw_t *state = context;
    lv_area_t pixel = {state->area.x1 + x, state->area.y1 + y,
                       state->area.x1 + x + w - 1, state->area.y1 + y + h - 1};
    lv_draw_rect(state->draw, &state->style, &pixel);
}

static void binding_code_draw(lv_event_t *event)
{
    binding_code_draw_t state = {.draw = lv_event_get_draw_ctx(event)};
    lv_obj_get_coords(lv_event_get_target(event), &state.area);
    lv_draw_rect_dsc_init(&state.style);
    state.style.bg_color = lv_color_hex(0xFFE066);
    state.style.bg_opa = LV_OPA_COVER;
    state.style.border_width = 0;
    state.style.radius = 0;
    xiaotai_verification_code_draw(s_previous_verification_code,
        state.area.x2 - state.area.x1 + 1, state.area.y2 - state.area.y1 + 1,
        binding_code_fill, &state);
}

static atomic_bool s_binding_saved;
static bool s_binding_saved_displayed;

void starter_product_binding_saved(void)
{
    atomic_store(&s_binding_saved, true);
}

static bool binding_saved_pending(void)
{
    if (!atomic_load(&s_binding_saved)) return false;
    if (!platform_client_ready()) return true;
    atomic_store(&s_binding_saved, false);
    s_binding_saved_displayed = false;
    return false;
}

static void render_binding(lv_obj_t *screen)
{
    render_header(screen, XIAOTAI_UI_BIND_TITLE);
    if (atomic_load(&s_binding_saved)) {
        lv_obj_t *success = make_label(screen, XIAOTAI_UI_BIND_SUCCESS, 8, 112, 304,
                                       lv_color_hex(0x72DEF8));
        lv_obj_set_style_text_align(success, LV_TEXT_ALIGN_CENTER, 0);
        return;
    }
    const char *steps[] = {XIAOTAI_UI_BIND_URL, XIAOTAI_UI_BIND_ACCOUNT,
                           XIAOTAI_UI_BIND_ENTER};
    for (unsigned i = 0; i < 3U; ++i) {
        lv_obj_t *step = make_label(screen, steps[i], 8, 44 + i * 24, 304,
                                    lv_color_hex(i == 0U ? 0x72DEF8 : 0xFFFFFF));
        lv_obj_set_style_text_align(step, LV_TEXT_ALIGN_CENTER, 0);
    }
    lv_obj_t *code_panel = lv_obj_create(screen);
    lv_obj_set_pos(code_panel, 20, 120);
    lv_obj_set_size(code_panel, 280, 66);
    set_bg(code_panel, lv_color_hex(0x173B49));
    lv_obj_set_style_radius(code_panel, 12, 0);
    lv_obj_clear_flag(code_panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(code_panel, LV_OBJ_FLAG_CLICKABLE);
    /* Draw at actual widget coordinates after board layout scaling. */
    lv_obj_add_event_cb(code_panel, binding_code_draw, LV_EVENT_DRAW_MAIN, NULL);
    char countdown[96];
    s_binding_displayed_seconds = platform_client_verification_seconds_left();
    xiaotai_binding_countdown_text(countdown, sizeof(countdown), s_binding_displayed_seconds);
    s_binding_countdown_label = make_label(screen, countdown, 8, 191, 304,
                                          lv_color_hex(0x72DEF8));
    lv_obj_set_style_text_align(s_binding_countdown_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_t *waiting = make_label(screen,
                                   platform_client_provisioning()
                                       ? "等待绑定，验证码将语音播报 3 次"
                                       : "正在刷新验证码，请稍候…",
                                   8, 216, 304, lv_color_hex(0x8DA5B1));
    lv_obj_set_style_text_align(waiting, LV_TEXT_ALIGN_CENTER, 0);
}

static void sync_room_foreground(void)
{
    bool active = s_page == PAGE_ROOM || s_page == PAGE_ROOM_CODE ||
                  s_page == PAGE_ROOM_PASSWORD || s_page == PAGE_ROOM_LEAVE_CONFIRM;
    /* A pending incoming call is an overlay: it must keep the current media.
     * Runtime closes Room on explicit answer, before installing the call. */
    if (s_page == PAGE_CALL && starter_runtime_product_snapshot().call_incoming)
        return;
    if (active != s_room_ui_active &&
        starter_runtime_room_set_foreground(active) == ESP_OK)
        s_room_ui_active = active;
}

static void render_page(void)
{
#if !CONFIG_IDF_TARGET_ESP32P4
    if (s_display_mode != S3_DISPLAY_FULL) return;
#endif
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    script_ui_note_page(s_page);
#endif
#if defined(CONFIG_STARTER_SCRIPT_APP) || defined(CONFIG_STARTER_LUA_APP)
    if (atomic_load_explicit(&s_script_ui_ready, memory_order_acquire))
        starter_script_detach();
#endif
#ifdef CONFIG_STARTER_AQUARIUM
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    if (s_page!=PAGE_AQUARIUM) s_script_visit.token=0;
#endif
    starter_runtime_aquarium_foreground(s_page == PAGE_AQUARIUM);
#endif
    sync_room_foreground();
#if CONFIG_IDF_TARGET_ESP32P4
    p4_video_ui_reset();
#endif
    lv_obj_t *screen = lv_scr_act();
    s_binding_countdown_label = NULL;
    lv_obj_clean(screen);
    s_room_code_label = NULL;
    s_room_online_label = NULL;
    s_room_status_label = NULL;
    s_room_input_feedback_label = NULL;
    s_room_members_caption = NULL;
    memset(s_room_member_labels, 0, sizeof(s_room_member_labels));
    memset(s_room_member_status_labels, 0, sizeof(s_room_member_status_labels));
    s_room_page_label = NULL;
    s_room_previous_button = NULL;
    s_room_next_button = NULL;
    s_room_ptt_button = NULL;
    s_room_connecting_label = NULL;
    s_header_has_back = false;
    set_bg(screen, lv_color_hex(HOME_BACKGROUND_COLOR));
    lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *content = product_create_content(screen);
#ifdef CONFIG_STARTER_AQUARIUM
    s_aqua_canvas=NULL;
#endif
    s_clock = NULL;
    s_wifi_signal = NULL;
    memset(s_wifi_signal_bars, 0, sizeof(s_wifi_signal_bars));
    s_wifi_signal_revision = UINT32_MAX;
    s_wifi_signal_style = -1;
    s_date = NULL;
    s_state = NULL;
    s_subtitle = NULL;
    s_recognition_label = NULL;
    s_recognition_result = NULL;
    s_recognition_icon = NULL;
    s_recognition_cooldown_fill = NULL;
    s_recognition_ai_text = NULL;
    s_recognition_icon_part_count = 0;
    s_recognition_status_visible = false;
    s_hint = NULL;
    s_activity = NULL;
    s_face = NULL;
    s_rendered_expression[0] = '\0';
    s_ai_history_label = NULL;
    s_ai_history_panel = NULL;
    s_header_title = NULL;
    s_call_peer_label = NULL;
    s_call_status_label = NULL;
    s_call_accept_button = NULL;
    s_call_reject_button = NULL;
    s_call_mute_button = NULL;
#if CONFIG_IDF_TARGET_ESP32P4
    s_call_camera_button = NULL;
    s_call_rotate_button = NULL;
    s_call_rotation_hint_label = NULL;
#endif
    s_call_hangup_button = NULL;
    s_settings_volume = NULL;
    s_settings_speaker = NULL;
    s_settings_microphone = NULL;
    s_settings_microphone_sensitivity = NULL;
    s_settings_sleep = NULL;
    s_settings_acknowledgement = NULL;
    s_factory_reset_status_label = NULL;
    s_diagnostics_label = NULL;
    s_diagnostics_panel = NULL;
    s_diagnostics_due_ms = 0;
    s_diagnostics_text[0] = '\0';
    if (s_page == PAGE_HOME_FACE || s_page == PAGE_HOME_CLOCK) {
        s_idle_persona_stage = UINT8_MAX;
    }
    switch (s_page) {
    case PAGE_HOME_FACE:
    case PAGE_HOME_CLOCK: render_home(content); break;
    case PAGE_AI_CHAT: render_ai_chat(content); break;
    case PAGE_MENU: render_menu(content); break;
#if defined(CONFIG_STARTER_SCRIPT_APP) || defined(CONFIG_STARTER_LUA_APP)
    case PAGE_SCRIPT: render_script_page(content); break;
#endif
#ifdef CONFIG_STARTER_AQUARIUM
    case PAGE_AQUARIUM: render_aquarium(content);break;
#endif
    case PAGE_CONTACTS: render_contacts(content); break;
    case PAGE_CONTACT_DETAIL: render_contact_detail(content); break;
    case PAGE_EMOJIS: render_emojis(content); break;
    case PAGE_EMOJI_PREVIEW: render_emoji_preview(content); break;
    case PAGE_SETTINGS: render_settings(content); break;
    case PAGE_RESET_CONFIRM: render_factory_reset_confirmation(content); break;
    case PAGE_NETWORK: render_network(content); break;
    case PAGE_DIAGNOSTICS: render_diagnostics(content); break;
    case PAGE_BINDING: render_binding(content); break;
    case PAGE_CALL: render_call(content); break;
    case PAGE_CALL_RESULT: render_call_result(content); break;
    case PAGE_WECHAT_QR: render_wechat_qr(content); break;
    case PAGE_ROOM: render_room(content); break;
    case PAGE_ROOM_LEAVE_CONFIRM: render_room_leave_confirm(content); break;
    case PAGE_ROOM_CODE:
    case PAGE_ROOM_PASSWORD: render_room_input(content); break;
    default:
        s_page = PAGE_HOME_FACE;
        render_home(content);
        break;
    }
}

static const char *phase_text(starter_ai_ui_phase_t phase)
{
    switch (phase) {
    case STARTER_AI_UI_LISTENING: return "正在聆听";
    case STARTER_AI_UI_THINKING: return "AI 正在思考";
    case STARTER_AI_UI_SPEAKING: return "AI 回复中";
    default: return "小钛在这儿";
    }
}

typedef struct {
    lv_coord_t left_x;
    lv_coord_t left_y;
    lv_coord_t left_w;
    lv_coord_t left_h;
    lv_coord_t right_x;
    lv_coord_t right_y;
    lv_coord_t right_w;
    lv_coord_t right_h;
    lv_coord_t mouth_x;
    lv_coord_t mouth_y;
    lv_coord_t mouth_w;
    lv_coord_t mouth_h;
    lv_coord_t eye_radius;
    lv_coord_t mouth_radius;
    int16_t left_angle;
    int16_t right_angle;
    uint32_t color;
} expression_geometry_t;

typedef struct {
    uint32_t last_ms, slow_at_ms;
    bool rendered, throttled;
} expression_animation_budget_t;

static bool expression_animation_due(expression_animation_budget_t *budget,
                                     uint32_t now_ms, bool urgent)
{
    if (budget->throttled && (uint32_t)(now_ms - budget->slow_at_ms) >= 3000U)
        budget->throttled = false;
    uint32_t interval_ms = budget->throttled ? 200U : 100U;
    return urgent || !budget->rendered ||
        (uint32_t)(now_ms - budget->last_ms) >= interval_ms;
}

static void expression_animation_record(expression_animation_budget_t *budget,
                                        uint32_t now_ms, int64_t elapsed_us)
{
    budget->last_ms = now_ms;
    budget->rendered = true;
    if (elapsed_us >= 10000) {
        budget->throttled = true;
        budget->slow_at_ms = now_ms;
    }
}

static void clear_expression_part(const expression_geometry_t *geometry,
                                  bool left_eye,
                                  bool mouth,
                                  const lv_draw_rect_dsc_t *clear_dsc)
{
    lv_coord_t x = mouth ? geometry->mouth_x
                         : (left_eye ? geometry->left_x : geometry->right_x);
    lv_coord_t y = mouth ? geometry->mouth_y
                         : (left_eye ? geometry->left_y : geometry->right_y);
    lv_coord_t width = mouth ? geometry->mouth_w
                             : (left_eye ? geometry->left_w : geometry->right_w);
    lv_coord_t height = mouth ? geometry->mouth_h
                              : (left_eye ? geometry->left_h : geometry->right_h);
    /* Cover antialiasing at rounded edges without clearing the whole PSRAM
     * canvas.  All expression parts are separated, so these padded boxes do
     * not erase another part. */
    const lv_coord_t padding = 2;
    x = x > padding ? x - padding : 0;
    y = y > padding ? y - padding : 0;
    width = (lv_coord_t)(width + padding * 2);
    height = (lv_coord_t)(height + padding * 2);
    if (x + width > FACE_CANVAS_W) width = FACE_CANVAS_W - x;
    if (y + height > FACE_CANVAS_H) height = FACE_CANVAS_H - y;
    lv_canvas_draw_rect(s_face, x, y, width, height, clear_dsc);
}

#if CONFIG_IDF_TARGET_ESP32S3
/* Called with the LVGL lock held. Write native lv_color_t pixels so byte order
 * stays owned by LVGL; no per-dot objects, antialiasing or audio-thread work. */
static void draw_dot_mouth(uint32_t columns, lv_coord_t x, lv_coord_t y)
{
    static lv_color_t palette[7];
    static bool palette_ready;
    if (!palette_ready) {
        for (unsigned row = 0; row < 7U; ++row)
            palette[row] = lv_color_hex(row < 3U ? 0x55B8C4 :
                                        row < 5U ? 0x72C79B : 0xD8B66A);
        palette_ready = true;
    }
    lv_color_t background = lv_color_hex(HOME_BACKGROUND_COLOR);
    for (unsigned row = 0; row < 36U; ++row)
        for (unsigned col = 0; col < 66U; ++col)
            s_face_canvas_buffer[(y + row) * FACE_CANVAS_W + x + col] = background;
    for (unsigned col = 0; col < 7U; ++col) {
        unsigned height = (columns >> (col * 4U)) & 15U;
        if (height > 7U) height = 7U;
        if (height == 0U) height = 1U;
        for (unsigned row = 0; row < height; ++row)
            for (unsigned dy = 0; dy < 4U; ++dy)
                for (unsigned dx = 0; dx < 4U; ++dx)
                    s_face_canvas_buffer[(y + 32U - row * 5U + dy) * FACE_CANVAS_W +
                                         x + 6U + col * 9U + dx] = palette[row];
    }
}
#endif

static void apply_expression(const char *emotion,
                             starter_ai_ui_phase_t phase,
                             uint8_t activity_level)
{
    (void)phase;
    static expression_geometry_t previous_geometry;
    static bool previous_geometry_valid;
    static starter_playback_waveform_t previous_waveform;
    static bool previous_dots;
    static uint32_t previous_columns;
    if (s_face == NULL || s_face_canvas_buffer == NULL) {
        return;
    }
    const char *effective = emotion == NULL || emotion[0] == '\0'
                                ? "neutral" : emotion;
    /* An explicit server emotion owns the whole face. Only the default AI
     * face uses squinting eyes and a playback-driven mouth. */
    if (strcmp(effective, "calm") == 0) {
        effective = "neutral";
    } else if (strcmp(effective, "excited") == 0) {
        effective = "laughing";
    } else if (strcmp(effective, "curious") == 0) {
        effective = "confused";
    } else if (strcmp(effective, "proud") == 0) {
        effective = "confident";
    } else if (strcmp(effective, "moved") == 0) {
        effective = "loving";
    }
    if (activity_level > 3U) {
        activity_level = 3U;
    }

    expression_geometry_t geometry = {
        .left_x = 18, .left_y = 23, .left_w = 64, .left_h = 42,
        .right_x = 138, .right_y = 23, .right_w = 64, .right_h = 42,
        .mouth_x = 84, .mouth_y = 88, .mouth_w = 52, .mouth_h = 7,
        .eye_radius = LV_RADIUS_CIRCLE, .mouth_radius = 8,
        .color = 0xF4FCFF,
    };
    if (strcmp(effective, "neutral") == 0) {
        geometry.color = 0xF4FCFF;
    } else if (strcmp(effective, "happy") == 0) {
        geometry.left_y = 35; geometry.left_h = 22;
        geometry.right_y = 35; geometry.right_h = 22;
        geometry.mouth_x = 72; geometry.mouth_y = 80;
        geometry.mouth_w = 76; geometry.mouth_h = 13;
        geometry.color = 0x91F2C8;
    } else if (strcmp(effective, "laughing") == 0) {
        geometry.left_x = 12; geometry.left_y = 38;
        geometry.left_w = 72; geometry.left_h = 12;
        geometry.right_x = 136; geometry.right_y = 38;
        geometry.right_w = 72; geometry.right_h = 12;
        geometry.mouth_x = 66; geometry.mouth_y = 70;
        geometry.mouth_w = 88; geometry.mouth_h = 25;
        geometry.mouth_radius = LV_RADIUS_CIRCLE;
        geometry.color = 0x70F0BE;
    } else if (strcmp(effective, "funny") == 0) {
        geometry.left_x = 24; geometry.left_y = 20;
        geometry.left_w = 50; geometry.left_h = 48;
        geometry.right_x = 142; geometry.right_y = 39;
        geometry.right_w = 62; geometry.right_h = 12;
        geometry.mouth_x = 78; geometry.mouth_y = 84;
        geometry.mouth_w = 68; geometry.mouth_h = 9;
        geometry.left_angle = -80; geometry.right_angle = 80;
        geometry.color = 0xFFD67A;
    } else if (strcmp(effective, "sad") == 0) {
        geometry.left_x = 25; geometry.left_y = 37;
        geometry.left_w = 55; geometry.left_h = 14;
        geometry.right_x = 140; geometry.right_y = 37;
        geometry.right_w = 55; geometry.right_h = 14;
        geometry.mouth_x = 88; geometry.mouth_y = 90;
        geometry.mouth_w = 44; geometry.mouth_h = 5;
        geometry.left_angle = -100; geometry.right_angle = 100;
        geometry.color = 0x9FB2E8;
    } else if (strcmp(effective, "angry") == 0) {
        geometry.left_x = 18; geometry.left_y = 32;
        geometry.left_w = 66; geometry.left_h = 14;
        geometry.right_x = 136; geometry.right_y = 32;
        geometry.right_w = 66; geometry.right_h = 14;
        geometry.mouth_x = 78; geometry.mouth_y = 88;
        geometry.mouth_w = 64; geometry.mouth_h = 6;
        geometry.left_angle = 120; geometry.right_angle = -120;
        geometry.eye_radius = 5; geometry.color = 0xF28A8A;
    } else if (strcmp(effective, "crying") == 0) {
        geometry.left_x = 28; geometry.left_y = 32;
        geometry.left_w = 48; geometry.left_h = 22;
        geometry.right_x = 144; geometry.right_y = 32;
        geometry.right_w = 48; geometry.right_h = 22;
        geometry.mouth_x = 92; geometry.mouth_y = 90;
        geometry.mouth_w = 36; geometry.mouth_h = 9;
        geometry.left_angle = -130; geometry.right_angle = 130;
        geometry.color = 0x6DC9F2;
    } else if (strcmp(effective, "loving") == 0) {
        geometry.left_x = 31; geometry.left_y = 19;
        geometry.left_w = 46; geometry.left_h = 50;
        geometry.right_x = 143; geometry.right_y = 19;
        geometry.right_w = 46; geometry.right_h = 50;
        geometry.mouth_x = 74; geometry.mouth_y = 82;
        geometry.mouth_w = 72; geometry.mouth_h = 12;
        geometry.eye_radius = 12; geometry.color = 0xFF8EBB;
    } else if (strcmp(effective, "embarrassed") == 0) {
        geometry.left_x = 29; geometry.left_y = 42;
        geometry.left_w = 50; geometry.left_h = 9;
        geometry.right_x = 141; geometry.right_y = 42;
        geometry.right_w = 50; geometry.right_h = 9;
        geometry.mouth_x = 94; geometry.mouth_y = 84;
        geometry.mouth_w = 32; geometry.mouth_h = 7;
        geometry.left_angle = 70; geometry.right_angle = -70;
        geometry.color = 0xF4A3C2;
    } else if (strcmp(effective, "surprised") == 0) {
        geometry.left_x = 26; geometry.left_y = 16;
        geometry.left_w = 54; geometry.left_h = 56;
        geometry.right_x = 140; geometry.right_y = 16;
        geometry.right_w = 54; geometry.right_h = 56;
        geometry.mouth_x = 96; geometry.mouth_y = 78;
        geometry.mouth_w = 28; geometry.mouth_h = 28;
        geometry.mouth_radius = LV_RADIUS_CIRCLE;
        geometry.color = 0xFFF2A8;
    } else if (strcmp(effective, "shocked") == 0) {
        geometry.left_x = 15; geometry.left_y = 11;
        geometry.left_w = 72; geometry.left_h = 64;
        geometry.right_x = 133; geometry.right_y = 11;
        geometry.right_w = 72; geometry.right_h = 64;
        geometry.mouth_x = 90; geometry.mouth_y = 73;
        geometry.mouth_w = 40; geometry.mouth_h = 34;
        geometry.mouth_radius = LV_RADIUS_CIRCLE;
        geometry.color = 0xFFC779;
    } else if (strcmp(effective, "thinking") == 0) {
        geometry.left_x = 22; geometry.left_y = 26;
        geometry.left_w = 60; geometry.left_h = 24;
        geometry.right_x = 150; geometry.right_y = 39;
        geometry.right_w = 42; geometry.right_h = 17;
        geometry.mouth_x = 110; geometry.mouth_y = 87;
        geometry.mouth_w = 38; geometry.mouth_h = 6;
        geometry.left_angle = -70;
        geometry.color = 0xC4A7F2;
    } else if (strcmp(effective, "winking") == 0) {
        geometry.left_x = 20; geometry.left_y = 28;
        geometry.left_w = 62; geometry.left_h = 38;
        geometry.right_x = 138; geometry.right_y = 44;
        geometry.right_w = 64; geometry.right_h = 6;
        geometry.mouth_x = 72; geometry.mouth_y = 82;
        geometry.mouth_w = 76; geometry.mouth_h = 12;
        geometry.color = 0x91F2C8;
    } else if (strcmp(effective, "cool") == 0) {
        geometry.left_x = 10; geometry.left_y = 32;
        geometry.left_w = 78; geometry.left_h = 19;
        geometry.right_x = 132; geometry.right_y = 32;
        geometry.right_w = 78; geometry.right_h = 19;
        geometry.mouth_x = 87; geometry.mouth_y = 88;
        geometry.mouth_w = 46; geometry.mouth_h = 6;
        geometry.eye_radius = 3; geometry.color = 0x72DEF8;
    } else if (strcmp(effective, "relaxed") == 0) {
        geometry.left_x = 24; geometry.left_y = 42;
        geometry.left_w = 58; geometry.left_h = 8;
        geometry.right_x = 138; geometry.right_y = 42;
        geometry.right_w = 58; geometry.right_h = 8;
        geometry.mouth_x = 82; geometry.mouth_y = 83;
        geometry.mouth_w = 56; geometry.mouth_h = 8;
        geometry.color = 0xB9E9DB;
    } else if (strcmp(effective, "delicious") == 0) {
        geometry.left_x = 24; geometry.left_y = 37;
        geometry.left_w = 56; geometry.left_h = 16;
        geometry.right_x = 140; geometry.right_y = 37;
        geometry.right_w = 56; geometry.right_h = 16;
        geometry.mouth_x = 70; geometry.mouth_y = 78;
        geometry.mouth_w = 80; geometry.mouth_h = 18;
        geometry.mouth_radius = LV_RADIUS_CIRCLE;
        geometry.color = 0xFFB86B;
    } else if (strcmp(effective, "kissy") == 0) {
        geometry.left_x = 25; geometry.left_y = 40;
        geometry.left_w = 55; geometry.left_h = 10;
        geometry.right_x = 140; geometry.right_y = 40;
        geometry.right_w = 55; geometry.right_h = 10;
        geometry.mouth_x = 99; geometry.mouth_y = 78;
        geometry.mouth_w = 22; geometry.mouth_h = 22;
        geometry.mouth_radius = LV_RADIUS_CIRCLE;
        geometry.color = 0xFF91B8;
    } else if (strcmp(effective, "confident") == 0) {
        geometry.left_x = 18; geometry.left_y = 34;
        geometry.left_w = 66; geometry.left_h = 18;
        geometry.right_x = 136; geometry.right_y = 34;
        geometry.right_w = 66; geometry.right_h = 18;
        geometry.mouth_x = 78; geometry.mouth_y = 84;
        geometry.mouth_w = 64; geometry.mouth_h = 8;
        geometry.left_angle = -80; geometry.right_angle = 80;
        geometry.color = 0x7DE7D0;
    } else if (strcmp(effective, "sleepy") == 0) {
        geometry.left_x = 20; geometry.left_y = 47;
        geometry.left_w = 64; geometry.left_h = 6;
        geometry.right_x = 136; geometry.right_y = 47;
        geometry.right_w = 64; geometry.right_h = 6;
        geometry.mouth_x = 95; geometry.mouth_y = 88;
        geometry.mouth_w = 30; geometry.mouth_h = 4;
        geometry.color = 0xB7C7D0;
    } else if (strcmp(effective, "silly") == 0) {
        geometry.left_x = 21; geometry.left_y = 20;
        geometry.left_w = 58; geometry.left_h = 48;
        geometry.right_x = 143; geometry.right_y = 37;
        geometry.right_w = 55; geometry.right_h = 15;
        geometry.mouth_x = 80; geometry.mouth_y = 82;
        geometry.mouth_w = 70; geometry.mouth_h = 10;
        geometry.left_angle = 90; geometry.right_angle = -120;
        geometry.color = 0xFFE17C;
    } else if (strcmp(effective, "confused") == 0) {
        geometry.left_x = 18; geometry.left_y = 25;
        geometry.left_w = 65; geometry.left_h = 28;
        geometry.right_x = 144; geometry.right_y = 39;
        geometry.right_w = 50; geometry.right_h = 18;
        geometry.mouth_x = 91; geometry.mouth_y = 88;
        geometry.mouth_w = 38; geometry.mouth_h = 6;
        geometry.left_angle = -100; geometry.right_angle = -60;
        geometry.color = 0xC8B8F6;
    } else if (strcmp(effective, "listening") == 0) {
        geometry.left_x = 19; geometry.left_y = 20;
        geometry.left_w = 64;
        geometry.left_h = (lv_coord_t)(42 + activity_level * 3U);
        geometry.right_x = 137; geometry.right_y = 20;
        geometry.right_w = 64; geometry.right_h = geometry.left_h;
        geometry.mouth_x = 88; geometry.mouth_y = 86;
        geometry.mouth_w = 44;
        geometry.mouth_h = (lv_coord_t)(6 + activity_level * 2U);
        geometry.color = 0x72DEF8;
    } else if (strcmp(effective, "ambient") == 0) {
        geometry.left_x = 26; geometry.left_y = 29;
        geometry.left_w = 56;
        geometry.left_h = (lv_coord_t)(28 + activity_level * 2U);
        geometry.right_x = 138; geometry.right_y = 29;
        geometry.right_w = 56; geometry.right_h = geometry.left_h;
        geometry.mouth_x = 98; geometry.mouth_y = 88;
        geometry.mouth_w = 24;
        geometry.mouth_h = (lv_coord_t)(4 + activity_level);
        geometry.color = 0x91B9C9;
    } else if (strcmp(effective, "speech") == 0) {
        geometry.left_x = 19; geometry.left_y = 34;
        geometry.left_w = 64; geometry.left_h = 22;
        geometry.right_x = 137; geometry.right_y = 34;
        geometry.right_w = 64; geometry.right_h = 22;
        geometry.mouth_x = 76; geometry.mouth_y = 78;
        geometry.mouth_w = 68;
        geometry.mouth_h = (lv_coord_t)(10 + activity_level * 4U);
        geometry.mouth_radius = LV_RADIUS_CIRCLE;
        geometry.color = 0x78F0CF;
    } else {
        /* 未知 tag 由 runtime 选择正向回退；这里保持安全的开心表情。 */
        geometry.left_y = 35; geometry.left_h = 22;
        geometry.right_y = 35; geometry.right_h = 22;
        geometry.mouth_x = 72; geometry.mouth_y = 80;
        geometry.mouth_w = 76; geometry.mouth_h = 13;
        geometry.color = 0x91F2C8;
    }

    if (s_page == PAGE_HOME_FACE && s_face_default_ai && !s_face_tag_active) {
        /* Draw fixed squinting eyes once on entry. PCM and microphone activity
         * only affect the mouth; there is no blink timer during AI playback. */
        geometry.left_x = 18; geometry.left_y = 43;
        geometry.left_w = 64; geometry.left_h = 6;
        geometry.right_x = 138; geometry.right_y = 43;
        geometry.right_w = 64; geometry.right_h = 6;
        geometry.eye_radius = 3;
    }
    bool dots = false;
#if CONFIG_IDF_TARGET_ESP32S3
    dots = s_page == PAGE_HOME_FACE && s_face_default_ai && !s_face_tag_active;
    if (dots) geometry.color = 0xF4FCFF;
#endif
    uint32_t columns = dots && s_playback_waveform.active ? s_playback_waveform.columns : 0U;
    bool waveform = !dots && s_page == PAGE_HOME_FACE && !s_face_tag_active &&
                    s_playback_waveform.active;
    if (dots) {
        geometry.mouth_x = 77; geometry.mouth_y = 70;
        geometry.mouth_w = 66; geometry.mouth_h = 36;
        geometry.mouth_radius = 0;
    } else if (waveform) {
        /* Keep a fixed clearing box below every emotion's eyes. */
        geometry.mouth_x = 68; geometry.mouth_y = 78;
        geometry.mouth_w = 84; geometry.mouth_h = 28;
    } else if (!s_face_tag_active && phase == STARTER_AI_UI_SPEAKING &&
        strcmp(effective, "speech") != 0) {
        geometry.mouth_h = (lv_coord_t)(geometry.mouth_h + activity_level * 2U);
    }
    bool previous_valid = previous_geometry_valid && s_rendered_expression[0] != '\0';
    bool eyes_changed = !previous_valid || geometry.color != previous_geometry.color ||
        geometry.eye_radius != previous_geometry.eye_radius ||
        geometry.left_x != previous_geometry.left_x || geometry.left_y != previous_geometry.left_y ||
        geometry.left_w != previous_geometry.left_w || geometry.left_h != previous_geometry.left_h ||
        geometry.right_x != previous_geometry.right_x || geometry.right_y != previous_geometry.right_y ||
        geometry.right_w != previous_geometry.right_w || geometry.right_h != previous_geometry.right_h;
    bool mouth_changed = !previous_valid || geometry.color != previous_geometry.color ||
        geometry.mouth_radius != previous_geometry.mouth_radius ||
        geometry.mouth_x != previous_geometry.mouth_x || geometry.mouth_y != previous_geometry.mouth_y ||
        geometry.mouth_w != previous_geometry.mouth_w || geometry.mouth_h != previous_geometry.mouth_h ||
        dots != previous_dots || (dots && columns != previous_columns) ||
        waveform != previous_waveform.active ||
        (waveform && memcmp(s_playback_waveform.points, previous_waveform.points,
                            sizeof(previous_waveform.points)) != 0);
    if (!eyes_changed && !mouth_changed) return;

    /* Canvas draw calls invalidate the entire image in LVGL 8. Batch them
     * while holding the existing UI lock, then submit one damaged region.
     * Preserve an outer caller's invalidation setting. No audio lock is used. */
    lv_disp_t *display = lv_obj_get_disp(s_face);
    bool invalidation_enabled = lv_disp_is_invalidation_enabled(display);
    lv_disp_enable_invalidation(display, false);
    lv_color_t color = lv_color_hex(geometry.color);
    lv_draw_rect_dsc_t eye_dsc;
    lv_draw_rect_dsc_init(&eye_dsc);
    eye_dsc.bg_color = color;
    eye_dsc.bg_opa = LV_OPA_COVER;
    eye_dsc.radius = geometry.eye_radius;
    lv_draw_rect_dsc_t mouth_dsc;
    lv_draw_rect_dsc_init(&mouth_dsc);
    mouth_dsc.bg_color = color;
    mouth_dsc.bg_opa = LV_OPA_COVER;
    mouth_dsc.radius = geometry.mouth_radius;
    if (previous_valid) {
        lv_draw_rect_dsc_t clear_dsc;
        lv_draw_rect_dsc_init(&clear_dsc);
        clear_dsc.bg_color = lv_color_hex(HOME_BACKGROUND_COLOR);
        clear_dsc.bg_opa = LV_OPA_COVER;
        clear_dsc.radius = 0;
        if (eyes_changed) {
            clear_expression_part(&previous_geometry, true, false, &clear_dsc);
            clear_expression_part(&previous_geometry, false, false, &clear_dsc);
        }
        if (mouth_changed && !(dots && previous_dots))
            clear_expression_part(&previous_geometry, false, true, &clear_dsc);
    }
    if (eyes_changed) {
        lv_canvas_draw_rect(s_face, geometry.left_x, geometry.left_y,
                            geometry.left_w, geometry.left_h, &eye_dsc);
        lv_canvas_draw_rect(s_face, geometry.right_x, geometry.right_y,
                            geometry.right_w, geometry.right_h, &eye_dsc);
    }
    if (mouth_changed && dots) {
#if CONFIG_IDF_TARGET_ESP32S3
        draw_dot_mouth(columns, geometry.mouth_x, geometry.mouth_y);
#endif
    } else if (mouth_changed && waveform) {
        lv_point_t points[STARTER_PLAYBACK_WAVEFORM_POINTS];
        for (size_t i = 0; i < STARTER_PLAYBACK_WAVEFORM_POINTS; ++i) {
            points[i].x = (lv_coord_t)(70 + i * 80 /
                (STARTER_PLAYBACK_WAVEFORM_POINTS - 1U));
            points[i].y = (lv_coord_t)(92 - s_playback_waveform.points[i] * 12 / 16);
        }
        lv_draw_line_dsc_t line_dsc;
        lv_draw_line_dsc_init(&line_dsc);
        line_dsc.color = color;
        line_dsc.width = 2;
        line_dsc.opa = LV_OPA_COVER;
        line_dsc.round_start = true;
        line_dsc.round_end = true;
        lv_canvas_draw_line(s_face, points, STARTER_PLAYBACK_WAVEFORM_POINTS,
                            &line_dsc);
    } else if (mouth_changed) {
        lv_canvas_draw_rect(s_face, geometry.mouth_x, geometry.mouth_y,
                            geometry.mouth_w, geometry.mouth_h, &mouth_dsc);
    }
    lv_disp_enable_invalidation(display, invalidation_enabled);
    if (eyes_changed) {
        lv_obj_invalidate(s_face);
    } else {
        /* Image zoom (pivot 0,0) is independent of object style transforms.
         * Pass screen coordinates; LVGL applies ancestor transforms/clipping. */
        lv_area_t coords;
        lv_obj_get_coords(s_face, &coords);
        uint32_t zoom = lv_img_get_zoom(s_face);
        lv_coord_t x1 = geometry.mouth_x < previous_geometry.mouth_x ?
            geometry.mouth_x : previous_geometry.mouth_x;
        lv_coord_t y1 = geometry.mouth_y < previous_geometry.mouth_y ?
            geometry.mouth_y : previous_geometry.mouth_y;
        lv_coord_t x2 = geometry.mouth_x + geometry.mouth_w;
        lv_coord_t y2 = geometry.mouth_y + geometry.mouth_h;
        if (previous_geometry.mouth_x + previous_geometry.mouth_w > x2)
            x2 = previous_geometry.mouth_x + previous_geometry.mouth_w;
        if (previous_geometry.mouth_y + previous_geometry.mouth_h > y2)
            y2 = previous_geometry.mouth_y + previous_geometry.mouth_h;
        lv_area_t damage = {
            .x1 = coords.x1 + (x1 - 2) * zoom / 256,
            .y1 = coords.y1 + (y1 - 2) * zoom / 256,
            .x2 = coords.x1 + ((x2 + 2) * zoom + 255) / 256,
            .y2 = coords.y1 + ((y2 + 2) * zoom + 255) / 256,
        };
        lv_obj_invalidate_area(s_face, &damage);
    }
    previous_geometry = geometry;
    previous_geometry_valid = true;
    previous_waveform = s_playback_waveform;
    previous_waveform.active = waveform;
    previous_dots = dots;
    previous_columns = columns;
}

static void append_ai_history(const char *subtitle)
{
    if (subtitle == NULL || subtitle[0] == '\0' ||
        strcmp(subtitle, s_last_history_subtitle) == 0) {
        return;
    }
    size_t used = strlen(s_ai_history);
    size_t available = sizeof(s_ai_history) - used;
    if (available > 1U) {
        (void)snprintf(s_ai_history + used, available, "%s%s",
                       used == 0U ? "" : "\n", subtitle);
    }
    (void)snprintf(s_last_history_subtitle,
                   sizeof(s_last_history_subtitle), "%s", subtitle);
}

static void update_ota_notice(void)
{
    static lv_obj_t *ota_notice;
    bool visible = starter_ota_reboot_notice();
    if (visible && !ota_notice) {
        ota_notice = lv_obj_create(lv_layer_top());
        lv_obj_set_size(ota_notice, 272, 64);
        set_bg(ota_notice, lv_color_hex(0x101820));
        lv_obj_set_style_radius(ota_notice, 8, 0);
        lv_obj_set_style_pad_all(ota_notice, 8, 0);
        lv_obj_clear_flag(ota_notice, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t *message = make_label(ota_notice, "Firmware update: restarting...",
                                        0, 0, 248, lv_color_hex(0xFFFFFF));
        lv_obj_set_style_text_align(message, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(message);
        lv_obj_center(ota_notice);
    } else if (ota_notice && !visible) {
        lv_obj_del(ota_notice);
        ota_notice = NULL;
    }
}

#ifdef CONFIG_STARTER_AQUARIUM
static bool aqua_shows_standard_call(bool in_aquarium, bool incoming, bool wechat, bool video,
                                     starter_runtime_state_t state)
{
    return in_aquarium && !wechat && (incoming || state == STARTER_RUNTIME_CALL_INCOMING ||
        state == STARTER_RUNTIME_CALL_CONNECTING ||
        (state == STARTER_RUNTIME_CALL_ACTIVE && !video));
}

#endif

static void dispatch_voice_ack(starter_runtime_status_t runtime, bool call_now, int64_t now)
{
    if (s_pending_ai_ack.expires_ms != 0) {
        if (now > s_pending_ai_ack.expires_ms || call_now ||
            runtime.state == STARTER_RUNTIME_AI_ACTIVE) {
            starter_media_finish_ai_ack(s_pending_ai_ack.wake_token);
            s_pending_ai_ack.expires_ms = 0;
        } else if (runtime.state == STARTER_RUNTIME_AI_CONNECTING &&
                   runtime.session_generation == s_pending_ai_ack.expected_session) {
            s_pending_ai_ack.playback_epoch = starter_media_playback_epoch();
            if (xQueueOverwrite(s_ai_ack_queue, &s_pending_ai_ack) != pdTRUE)
                starter_media_finish_ai_ack(s_pending_ai_ack.wake_token);
            s_pending_ai_ack.expires_ms = 0;
        }
    }
}

#if !CONFIG_IDF_TARGET_ESP32P4
static lv_obj_t *s_light_labels[4];

static void reduced_product_tick(lv_timer_t *timer)
{
    (void)timer;
    const int64_t now = monotonic_ms();
    preferences_poll();
    uint8_t previous_volume = s_preferences.volume;
    bool previous_mic_mute = s_preferences.microphone_muted;
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    product_ui_event_t event;
    for (uint8_t i = 0; i < PRODUCT_VOICE_QUEUE_LENGTH &&
                        xQueueReceive(s_voice_queue, &event, 0) == pdTRUE; ++i) {
        if (!event.script) handle_voice_result(&event.voice, now);
    }
#else
    starter_voice_result_t result;
    for (uint8_t i = 0; i < PRODUCT_VOICE_QUEUE_LENGTH &&
                        xQueueReceive(s_voice_queue, &result, 0) == pdTRUE; ++i) {
        handle_voice_result(&result, now);
    }
#endif
    if (s_preferences.volume != previous_volume ||
        s_preferences.microphone_muted != previous_mic_mute) {
        atomic_store(&s_reduced_feedback_tone, true);
    }
    const starter_runtime_status_t runtime = starter_runtime_status_snapshot();
    starter_service_status_t service = {0};
    (void)starter_runtime_service_status(&service);
    const bool incoming = service.incoming || runtime.state == STARTER_RUNTIME_CALL_INCOMING;
    const bool connecting = runtime.state == STARTER_RUNTIME_CALL_CONNECTING;
    const bool call = incoming || connecting || runtime.state == STARTER_RUNTIME_CALL_ACTIVE;
    s_call_ring_kind = incoming ? CALL_RING_INCOMING :
                       connecting ? CALL_RING_OUTGOING : CALL_RING_NONE;
    static starter_runtime_state_t previous_state;
    static bool previous_call;
    if (call && !previous_call) {
        (void)xQueueReset(s_ai_ack_queue);
        starter_media_set_microphone_muted(s_preferences.microphone_muted);
        (void)starter_runtime_call_set_microphone_muted(s_preferences.microphone_muted);
    }
    previous_call = call;
    if (runtime.state == STARTER_RUNTIME_WAITING &&
        (previous_state == STARTER_RUNTIME_AI_CONNECTING ||
         previous_state == STARTER_RUNTIME_AI_ACTIVE)) {
        atomic_store(&s_reduced_feedback_tone, true);
    }
    previous_state = runtime.state;
    dispatch_voice_ack(runtime, call, now);

    if (s_display_mode == S3_DISPLAY_HEADLESS) return;
    const starter_runtime_face_snapshot_t face = starter_runtime_face_snapshot();
    const starter_media_status_t media = starter_media_status();
    const char *activity = "Ready";
    if (call) activity = "Call";
    else if (runtime.state == STARTER_RUNTIME_AI_CONNECTING) activity = "Connecting";
    else if (runtime.state == STARTER_RUNTIME_AI_ACTIVE) {
        activity = face.ai_phase == STARTER_AI_UI_SPEAKING ? "Answering" :
                   face.ai_phase == STARTER_AI_UI_THINKING ? "Thinking" : "Listening";
    }
    char volume[28];
    snprintf(volume, sizeof(volume), "Vol %u/10%s", (unsigned)s_preferences.volume,
             s_preferences.speaker_muted ? " mute" : "");
    const char *lines[] = {
        wifi_manager_connected() ? "Wi-Fi online" :
            wifi_manager_provisioning() ? "Wi-Fi setup" : "Wi-Fi offline",
        runtime.state == STARTER_RUNTIME_WAITING && runtime.last_error ? "Connection error" : activity,
        volume,
        media.microphone_muted ? "Mic muted" : "Mic on",
    };
    char code_line[22];
    char expiry_line[22];
    char ap_line[22];
    if (s_display_mode == S3_DISPLAY_OLED_TEXT && wifi_manager_provisioning()) {
        snprintf(ap_line, sizeof(ap_line), "AP: %.17s", wifi_manager_provisioning_ssid());
        lines[0] = "Wi-Fi setup";
        lines[1] = ap_line;
        lines[2] = wifi_manager_provisioning_url();
        lines[3] = "";
    } else if (binding_saved_pending()) {
        lines[0] = s_display_mode == S3_DISPLAY_OLED_TEXT ? "Binding saved" : XIAOTAI_UI_BIND_SUCCESS;
        lines[1] = "";
        lines[2] = "";
        lines[3] = "";
    } else if (wifi_manager_connected() && platform_client_binding_required()) {
        const char *code = platform_client_verification_code();
        unsigned remaining = platform_client_verification_seconds_left();
        lines[0] = s_display_mode == S3_DISPLAY_OLED_TEXT ? "xiaotai.chat" : XIAOTAI_UI_BIND_URL;
        if (code[0] != '\0' && remaining > 0U) {
            snprintf(code_line, sizeof(code_line), "Code: %.6s", code);
            snprintf(expiry_line, sizeof(expiry_line), "%u s left", remaining);
            lines[1] = code_line;
            lines[2] = expiry_line;
        } else {
            lines[1] = "Waiting for code";
            lines[2] = "";
        }
        lines[3] = "";
    }
    if (s_display_mode == S3_DISPLAY_OLED_TEXT) {
        if (s_text_display->render(lines) != ESP_OK) {
            ESP_LOGW(TAG, "text display unavailable; voice retained");
            s_text_display->stop();
            s_display_mode = S3_DISPLAY_HEADLESS;
        }
        return;
    }
    for (unsigned i = 0; i < sizeof(lines) / sizeof(lines[0]); ++i) {
        label_set_text_if_changed(s_light_labels[i], lines[i]);
    }
}

static void headless_product_task(void *argument)
{
    (void)argument;
    for (;;) {
        reduced_product_tick(NULL);
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}
#endif

static void product_tick(lv_timer_t *timer)
{
    const int64_t refresh_started_us = esp_timer_get_time();
    (void)timer;
    int64_t expression_elapsed_us = 0;
    int64_t now = monotonic_ms();
    update_ota_notice();
    bool voice_state_changed = false;
    preferences_poll();
#if !CONFIG_IDF_TARGET_ESP32P4
    if (s_page == PAGE_CONTACT_DETAIL && s_contact_video_visible != contact_video_available())
        render_page();
#endif
    static int rendered_save_status;
    int save_status = atomic_load(&s_preferences_save_status);
    if (save_status != rendered_save_status) {
        bool was_failed = rendered_save_status == PREFERENCES_FAILED;
        rendered_save_status = save_status;
        if (s_page == PAGE_SETTINGS &&
            (was_failed || save_status == PREFERENCES_FAILED)) render_page();
        if (save_status == PREFERENCES_FAILED) {
            set_voice_feedback("设置未保存，请在设置中重试", now);
            voice_state_changed = true;
        }
    }
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    script_ui_request_t script_requests[PRODUCT_VOICE_QUEUE_LENGTH];
    unsigned script_request_count=0;
    product_ui_event_t event;
    for (uint8_t i=0;i<PRODUCT_VOICE_QUEUE_LENGTH &&
                        xQueueReceive(s_voice_queue,&event,0)==pdTRUE;++i) {
        if (event.script) script_requests[script_request_count++]=event.request;
        else {
            handle_voice_result(&event.voice,now);
            voice_state_changed=true;
        }
    }
#else
    starter_voice_result_t voice_result;
    for (uint8_t i = 0; i < PRODUCT_VOICE_QUEUE_LENGTH &&
                        xQueueReceive(s_voice_queue, &voice_result, 0) == pdTRUE;
         ++i) {
        handle_voice_result(&voice_result, now);
        voice_state_changed = true;
    }
#endif
    if (s_voice_feedback[0] != '\0' && now >= s_voice_feedback_hide_ms) {
        s_voice_feedback[0] = '\0';
        refresh_room_input_feedback();
        if (s_page == PAGE_ROOM_LEAVE_CONFIRM ||
            (s_page == PAGE_ROOM && s_room_code_label == NULL)) {
            render_page();
        }
        s_wifi_notice = WIFI_NOTICE_NONE;
        voice_state_changed = true;
    }
    const int64_t queue_finished_us = esp_timer_get_time();
    starter_runtime_status_t runtime = starter_runtime_status_snapshot();
    const int64_t runtime_finished_us = esp_timer_get_time();
    starter_runtime_product_snapshot_t product = starter_runtime_product_snapshot();
    const int64_t product_finished_us = esp_timer_get_time();
    starter_media_status_t media = starter_media_status();
    const int64_t media_finished_us = esp_timer_get_time();
    bool runtime_changed = runtime.state != s_previous_runtime_state;
    bool call_now = product.call_incoming ||
                    runtime.state == STARTER_RUNTIME_CALL_INCOMING ||
                    runtime.state == STARTER_RUNTIME_CALL_CONNECTING ||
                    runtime.state == STARTER_RUNTIME_CALL_ACTIVE;
    bool call_before = s_previous_call_incoming ||
                        s_previous_runtime_state == STARTER_RUNTIME_CALL_INCOMING ||
                        s_previous_runtime_state == STARTER_RUNTIME_CALL_CONNECTING ||
                        s_previous_runtime_state == STARTER_RUNTIME_CALL_ACTIVE;
    bool session_idle = runtime.state == STARTER_RUNTIME_WAITING;
    bool remote_viewing = runtime.state == STARTER_RUNTIME_H5_ACTIVE;
    bool ai_now = runtime.state == STARTER_RUNTIME_AI_CONNECTING ||
                  runtime.state == STARTER_RUNTIME_AI_ACTIVE;
    bool home = s_page == PAGE_HOME_FACE || s_page == PAGE_HOME_CLOCK;
    bool local_app = false;
#if defined(CONFIG_STARTER_SCRIPT_APP) || defined(CONFIG_STARTER_LUA_APP)
    local_app = s_page == PAGE_SCRIPT;
#endif
    bool wifi_connected = wifi_manager_connected();
    bool wifi_failed = wifi_manager_connection_failed();
    if (s_page == PAGE_RESET_CONFIRM &&
        atomic_load(&s_factory_reset_status) != s_rendered_factory_reset_status) {
        render_page();
    }
    if (wifi_connected && !s_previous_wifi_connected) {
        s_pending_wifi_notice = WIFI_NOTICE_CONNECTED;
    }
    if (wifi_failed && !s_previous_wifi_failed) {
        s_pending_wifi_notice = WIFI_NOTICE_FAILED;
    }
    if (s_pending_wifi_notice == WIFI_NOTICE_CONNECTED &&
        wifi_connected && home && session_idle) {
        set_wifi_feedback(WIFI_NOTICE_CONNECTED, now);
        s_pending_wifi_notice = WIFI_NOTICE_NONE;
        voice_state_changed = true;
        note_interaction();
    }
    if (s_pending_wifi_notice == WIFI_NOTICE_FAILED &&
        wifi_failed && session_idle && !call_now && !local_app) {
        /* 失败后先在首页给出明确结果，再进入可执行的配网页。 */
        if (!home) {
            s_page = PAGE_HOME_FACE;
            render_page();
            home = true;
        }
        set_wifi_feedback(WIFI_NOTICE_FAILED, now);
        s_pending_wifi_notice = WIFI_NOTICE_NONE;
        voice_state_changed = true;
        note_interaction();
    }
    bool wifi_notice_visible = s_wifi_notice != WIFI_NOTICE_NONE;
    if (ai_now && runtime.session_generation != s_previous_ai_generation) {
        /* BOOT, screen and console bypass the acoustic-result queue. */
        if (runtime.session_generation != s_wake_debug_session) show_wake_debug(NULL, now);
        s_previous_ai_generation = runtime.session_generation;
        s_prefer_local_expression = false;
    }
    if (s_wake_debug_label != NULL && (now >= s_wake_debug_hide_ms || call_now)) {
        lv_obj_add_flag(s_wake_debug_label, LV_OBJ_FLAG_HIDDEN);
    }
    dispatch_voice_ack(runtime, call_now, now);

    /* 产品文档要求：Web 端远程查看时，两个首页均持续显示隐私状态。
     * 不能让此前定时出现的唤醒提示覆盖这一状态，也不能在查看期间自动
     * 息屏（下面的息屏条件以 session_idle 为前提）。 */
    if (remote_viewing && s_hint_visible) {
        s_hint_visible = false;
        if (s_hint != NULL) {
            lv_obj_add_flag(s_hint, LV_OBJ_FLAG_HIDDEN);
        }
    }

    /* starter_runtime_ai_start() is asynchronous: an accepted queue item is
     * not an accepted remote session.  Surface an AI setup failure explicitly
     * instead of leaving the acknowledgement as the last user-visible state.
     * A normal server idle close starts from AI_ACTIVE, so it is intentionally
     * not reported as a failed connection here. */
    if (s_previous_runtime_state == STARTER_RUNTIME_AI_CONNECTING &&
        session_idle && runtime.last_error != 0) {
        ESP_LOGW(TAG, "AI connection did not become active: error=%d",
                 runtime.last_error);
        set_voice_feedback("连接失败，请重新开始", now);
        voice_state_changed = true;
    }

    if (runtime_changed && session_idle &&
        s_previous_runtime_state != STARTER_RUNTIME_WAITING) {
        /* 会话/通话刚结束，从“刚安静下来”重新计时。 */
        note_interaction();
    }

    bool show_call_page = call_now;
#ifdef CONFIG_STARTER_AQUARIUM
    if (ai_now && s_page == PAGE_AQUARIUM
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
        && !aqua_script_owns_ai(&runtime)
#endif
    ) {
        s_page = PAGE_AI_CHAT;
        render_page();
    }
    const bool aquarium_call = aqua_shows_standard_call(s_page == PAGE_AQUARIUM,
        product.call_incoming, product.call_wechat, product.call_video, runtime.state);
    if (s_page == PAGE_AQUARIUM) {
        aqua_sync_standard_call(aquarium_call && product.call_incoming,
            aquarium_call && !product.call_incoming && runtime.state == STARTER_RUNTIME_CALL_CONNECTING);
        if (aquarium_call && runtime.state == STARTER_RUNTIME_CALL_ACTIVE) {
            static uint32_t followed_generation;
            if (followed_generation != runtime.session_generation &&
                starter_runtime_aquarium_follow_call(runtime.session_generation) == ESP_OK)
                followed_generation = runtime.session_generation;
        }
    }
    show_call_page = call_now && !aquarium_call;
#endif
    if (show_call_page) {
        if (s_ai_ack_queue != NULL) {
            (void)xQueueReset(s_ai_ack_queue);
        }
        note_interaction();
        if (s_page != PAGE_CALL) {
#if CONFIG_IDF_TARGET_ESP32P4
            s_call_rotation_hint = 0U;
            s_call_rotation_hint_hide_ms = 0;
#endif
#ifdef CONFIG_STARTER_AQUARIUM
            s_call_return_page = (product.call_video && s_page == PAGE_AQUARIUM)
                ? PAGE_HOME_FACE : s_page;
#else
            s_call_return_page = s_page;
#endif
            s_page = PAGE_CALL;
            starter_media_set_microphone_muted(s_preferences.microphone_muted);
            (void)starter_runtime_call_set_microphone_muted(
                s_preferences.microphone_muted);
            render_page();
        } else if (runtime_changed ||
                   product.call_microphone_muted != s_previous_call_microphone_muted
#if CONFIG_IDF_TARGET_ESP32P4
                   || product.call_camera_enabled != s_previous_call_camera_enabled
#endif
                   ) {
            refresh_call_controls(runtime, &product);
        }
    } else if (!call_now && call_before && s_page == PAGE_CALL) {
#if CONFIG_IDF_TARGET_ESP32P4
        s_call_rotation_hint = 0U;
        s_call_rotation_hint_hide_ms = 0;
#endif
        if (product.call_result[0] != '\0') {
            (void)snprintf(s_call_result, sizeof(s_call_result), "%s",
                           product.call_result);
            s_call_result_hide_ms = now + 2600;
            s_page = PAGE_CALL_RESULT;
        } else if (runtime.state != STARTER_RUNTIME_WAITING) {
            s_page = s_call_return_page;
        } else {
            s_page = PAGE_HOME_FACE;
        }
        render_page();
    }
    if (call_now && product.call_incoming) {
        s_call_ring_kind = CALL_RING_INCOMING;
    } else if (call_now && runtime.state == STARTER_RUNTIME_CALL_CONNECTING) {
        s_call_ring_kind = CALL_RING_OUTGOING;
    } else {
        s_call_ring_kind = CALL_RING_NONE;
    }
#if CONFIG_IDF_TARGET_ESP32P4
    if (s_call_rotation_hint_hide_ms != 0 &&
        now >= s_call_rotation_hint_hide_ms) {
        s_call_rotation_hint_hide_ms = 0;
        set_object_visible(s_call_rotation_hint_label, false);
    }
#endif
    if (s_page == PAGE_CALL_RESULT && now >= s_call_result_hide_ms) {
        s_page = PAGE_HOME_FACE;
        render_page();
    }

    /* Wi-Fi 已连但尚未绑定时，验证码页优先于所有空闲产品页。 */
    bool binding_saved = binding_saved_pending();
    if (binding_saved && !s_binding_saved_displayed) {
        s_binding_saved_displayed = true;
        s_page = PAGE_BINDING;
        render_page();
    }
    bool binding_required = platform_client_binding_required() || binding_saved;
    const char *verification_code = platform_client_verification_code();
    if (!binding_saved && !call_now && session_idle && wifi_connected && binding_required &&
        !wifi_notice_visible) {
        bool code_changed = strcmp(verification_code,
                                   s_previous_verification_code) != 0;
        if (code_changed) {
            (void)snprintf(s_previous_verification_code,
                           sizeof(s_previous_verification_code),
                           "%s",
                           verification_code);
        }
        note_interaction();
        if (s_page != PAGE_BINDING || code_changed) {
            s_page = PAGE_BINDING;
            render_page();
            ESP_LOGI(TAG, "binding code is visible on the product screen");
        }
    } else if (!binding_required && s_page == PAGE_BINDING) {
        memset(s_previous_verification_code,
               0,
               sizeof(s_previous_verification_code));
        s_page = PAGE_HOME_FACE;
        render_page();
    }

    if (s_page == PAGE_BINDING && s_binding_countdown_label != NULL) {
        unsigned seconds = platform_client_verification_seconds_left();
        if (seconds != s_binding_displayed_seconds) {
            char countdown[96];
            xiaotai_binding_countdown_text(countdown, sizeof(countdown), seconds);
            lv_label_set_text(s_binding_countdown_label, countdown);
            s_binding_displayed_seconds = seconds;
        }
    }

    /* 上面的通话/绑定跳转可能重建页面，后续刷新以当前页面为准。 */
    if (product.contact_guide_sequence != s_contact_guide_sequence) {
        s_contact_guide_sequence = product.contact_guide_sequence;
        if (!call_now && !binding_required) {
            s_page = PAGE_WECHAT_QR;
            render_page();
        }
    }
    home = s_page == PAGE_HOME_FACE || s_page == PAGE_HOME_CLOCK;

    bool contacts_changed = product.contact_count != s_previous_contact_count ||
                            memcmp(product.contacts, s_previous_contacts,
                                   sizeof(s_previous_contacts)) != 0;
    if ((s_page == PAGE_CONTACTS || s_page == PAGE_CONTACT_DETAIL) &&
        contacts_changed) {
        render_page();
    }
    if (s_page == PAGE_WECHAT_QR && product.wechat_contacts_checked &&
        product.wechat_contact_count > 0U && !call_now) {
        s_page = PAGE_HOME_FACE;
        render_page();
    } else if (s_page == PAGE_WECHAT_QR &&
               product.wechat_contacts_checked != s_wechat_qr_rendered_checked) {
        render_page();
    }
    bool room_changed = product.room_phase != s_previous_room_phase ||
                        product.room_ptt != s_previous_room_ptt ||
                        product.room_online_count != s_previous_room_online_count ||
                        strcmp(product.room_code, s_previous_room_code) != 0 ||
                        strcmp(product.room_message, s_previous_room_message) != 0;
    sync_room_foreground();
    if (s_page == PAGE_ROOM) {
        bool assigned = product.room_code[0] != '\0' ||
                        (product.room_phase != STARTER_ROOM_NONE &&
                         product.room_phase != STARTER_ROOM_ERROR);
        if (assigned && s_room_code_label != NULL) refresh_room_controls(&product);
        else if (room_changed || (assigned && s_room_code_label == NULL)) render_page();
    }

    if ((runtime.state == STARTER_RUNTIME_AI_ACTIVE ||
         runtime.state == STARTER_RUNTIME_AI_CONNECTING) &&
        product.caption_final) {
        append_ai_history(product.subtitle);
    }
    if (s_page == PAGE_AI_CHAT &&
        (runtime_changed || product.ai_phase != s_previous_ai_phase ||
         strcmp(product.subtitle, s_previous_subtitle) != 0)) {
        if (s_state != NULL) {
            lv_label_set_text(s_state,
                              product.ai_start_pending
                                  ? "AI 服务启动中"
                                  : runtime.state == STARTER_RUNTIME_AI_CONNECTING
                                  ? "正在连接 AI"
                                  : (runtime.state == STARTER_RUNTIME_AI_ACTIVE
                                         ? phase_text(product.ai_phase)
                                         : "AI 会话已结束"));
        }
        if (s_ai_history_label != NULL) {
            if (!product.caption_final && product.subtitle[0] != '\0') {
                (void)snprintf(s_ai_display, sizeof(s_ai_display), "%s%s%s",
                               s_ai_history,
                               s_ai_history[0] == '\0' ? "" : "\n",
                               product.subtitle);
                lv_label_set_text(s_ai_history_label, s_ai_display);
            } else {
                lv_label_set_text(s_ai_history_label,
                                  s_ai_history[0] == '\0'
                                      ? "请说，我在听。" : s_ai_history);
            }
            if (s_ai_history_panel != NULL) {
                lv_obj_scroll_to_y(s_ai_history_panel, LV_COORD_MAX,
                                   LV_ANIM_ON);
            }
        }
    }

    if (s_recognition_label != NULL && s_recognition_result != NULL) {
        if (s_recognition_icon != NULL) {
            bool enabled = starter_recognition_effective_enabled();
            lv_color_t color = lv_color_hex(enabled ? 0x72DEF8 : 0x647782);
            for (size_t i = 0; i < s_recognition_icon_part_count; ++i)
                lv_obj_set_style_bg_color(s_recognition_icon_parts[i], color, 0);
            lv_obj_set_style_text_color(s_recognition_ai_text, color, 0);
            int64_t remaining_ms = starter_recognition_cooldown_remaining_ms();
            if (remaining_ms >= 0) {
                lv_coord_t height = enabled && remaining_ms > 0 ?
                    (lv_coord_t)((remaining_ms * 18 + 59999) / 60000) : 0;
                if (height > 18) height = 18;
                lv_obj_set_size(s_recognition_cooldown_fill, 16, height);
                lv_obj_set_pos(s_recognition_cooldown_fill, 6, 23 - height);
                if (height > 0) lv_obj_clear_flag(s_recognition_cooldown_fill, LV_OBJ_FLAG_HIDDEN);
                else lv_obj_add_flag(s_recognition_cooldown_fill, LV_OBJ_FLAG_HIDDEN);
            }
        }
        char recognition[1728];
        starter_recognition_snapshot(recognition, sizeof(recognition));
        bool show = runtime.state == STARTER_RUNTIME_WAITING && !product.call_incoming &&
            (s_page == PAGE_HOME_FACE || s_page == PAGE_HOME_CLOCK) && recognition[0] != '\0';
        if (strcmp(recognition, s_previous_recognition)) {
            snprintf(s_previous_recognition, sizeof(s_previous_recognition), "%s", recognition);
            char *result = strchr(recognition, '\n');
            if (result != NULL) {
                *result++ = '\0';
                for (char *p = result; *p; ++p) if (*p == '\n') *p = ' ';
            }
            if (recognition[0] && strcmp(recognition, s_previous_recognition_status)) {
                size_t status_bytes = strnlen(recognition,
                    sizeof(s_previous_recognition_status) - 1U);
                memcpy(s_previous_recognition_status, recognition, status_bytes);
                s_previous_recognition_status[status_bytes] = '\0';
                s_recognition_status_until_ms = now + 5000;
            }
            lv_label_set_text(s_recognition_label, recognition);
            if (result == NULL) s_last_scrolled_result[0] = '\0';
            if (result != NULL && strcmp(result, s_last_scrolled_result)) {
                snprintf(s_last_scrolled_result, sizeof(s_last_scrolled_result), "%s", result);
                start_recognition_result_scroll(result == NULL ? "" : result);
            }
        }
        s_recognition_status_visible = show &&
            starter_recognition_status_visible(s_previous_recognition_status,
                                               s_recognition_status_until_ms, now);
        bool result_visible = show && strchr(s_previous_recognition, '\n') &&
            !s_recognition_result_finished;
        if (s_recognition_status_visible)
            lv_obj_clear_flag(s_recognition_label, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(s_recognition_label, LV_OBJ_FLAG_HIDDEN);
        if (result_visible)
            lv_obj_clear_flag(s_recognition_result, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(s_recognition_result, LV_OBJ_FLAG_HIDDEN);
        if (s_recognition_status_visible || result_visible) {
            if (s_hint != NULL) lv_obj_add_flag(s_hint, LV_OBJ_FLAG_HIDDEN);
            s_hint_visible = false;
        }
    }

    bool ambient_before = s_ambient_visible;
    if (now >= s_audio_wake_guard_until_ms &&
        media.audio_activity_level >= 2U && s_previous_audio_level < 2U) {
        note_interaction();
        if (runtime.state == STARTER_RUNTIME_WAITING &&
            (s_page == PAGE_HOME_FACE || s_page == PAGE_HOME_CLOCK)) {
            s_ambient_visible = true;
            s_ambient_hide_ms = now + PRODUCT_AMBIENT_VISIBLE_MS;
        }
    }
    s_previous_audio_level = media.audio_activity_level;

    uint16_t sleep_minutes = s_sleep_minutes[s_preferences.sleep_index];
    if (sleep_minutes != 0U && home && session_idle && s_display_awake &&
        now - s_last_interaction_ms >= (int64_t)sleep_minutes * 60000) {
        backlight_set(false);
    }

    if (home && session_idle && now >= s_hint_due_ms && !s_hint_visible &&
        !s_recognition_status_visible && s_recognition_result_finished) {
        s_hint_visible = true;
        s_hint_hide_ms = now + PRODUCT_HINT_VISIBLE_MS;
        if (s_hint != NULL) {
            lv_obj_clear_flag(s_hint, LV_OBJ_FLAG_HIDDEN);
            lv_obj_fade_in(s_hint, 180, 0);
        }
    }
    if (s_hint_visible && now >= s_hint_hide_ms) {
        s_hint_visible = false;
        s_hint_due_ms = now + PRODUCT_HINT_PERIOD_MS;
        if (s_hint != NULL) {
            lv_obj_add_flag(s_hint, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (s_ambient_visible && now >= s_ambient_hide_ms) {
        s_ambient_visible = false;
    }
    bool ambient_changed = ambient_before != s_ambient_visible;

    uint8_t idle_stage = 0U;
    if (session_idle) {
        int64_t idle_ms = now - s_last_interaction_ms;
        if (idle_ms >= PRODUCT_IDLE_SLEEPY_MS) {
            idle_stage = 2U;
        } else if (idle_ms >= PRODUCT_IDLE_DAYDREAM_MS) {
            idle_stage = 1U;
        }
    }
    bool idle_stage_changed = home && idle_stage != s_idle_persona_stage;

    uint32_t signal_revision = wifi_manager_signal_revision();
    if (s_wifi_signal != NULL && signal_revision != s_wifi_signal_revision) {
        int8_t rssi = 0;
        lv_color_t signal_color = lv_color_hex(0xF28A8A);
        uint8_t active_bars = 0U;
        int signal_style = 0;
        if (wifi_manager_signal_dbm(&rssi)) {
            signal_style = rssi >= -60 ? 3 : rssi >= -72 ? 2 : 1;
            signal_color = rssi >= -60 ? lv_color_hex(0x78F0CF)
                           : rssi >= -72 ? lv_color_hex(0xFFD67A)
                                         : lv_color_hex(0xF28A8A);
            active_bars = rssi >= -55 ? 4U
                          : rssi >= -65 ? 3U
                          : rssi >= -75 ? 2U : 1U;
        }
#if CONFIG_TIRTC_NETWORK_4G
        signal_style = signal_style * 5 + active_bars;
#endif
        if (signal_style != s_wifi_signal_style) {
            for (uint8_t i = 0; i < 4U; ++i) {
                if (s_wifi_signal_bars[i] != NULL) {
#if CONFIG_TIRTC_NETWORK_4G
                    lv_obj_set_style_bg_color(
                        s_wifi_signal_bars[i],
                        i < active_bars ? signal_color : lv_color_hex(0x29424C),
                        0);
#else
                    (void)active_bars;
                    lv_obj_set_style_text_color(s_wifi_signal_bars[i], signal_color, 0);
#endif
                }
            }
        }
        s_wifi_signal_style = signal_style;
        s_wifi_signal_revision = signal_revision;
    }

    if (s_clock != NULL || (s_page == PAGE_HOME_CLOCK && s_face != NULL)) {
        time_t current = time(NULL);
        struct tm local = {0};
        localtime_r(&current, &local);
        char clock_text[8];
        (void)snprintf(clock_text, sizeof(clock_text), "%02d:%02d",
                       local.tm_hour, local.tm_min);
        if (s_clock != NULL) {
            label_set_text_if_changed(s_clock, clock_text);
        }
        if (s_page == PAGE_HOME_CLOCK && s_face != NULL) {
            label_set_text_if_changed(s_face, clock_text);
            if (s_date != NULL) {
                char date_text[16];
                (void)strftime(date_text, sizeof(date_text), "%Y-%m-%d", &local);
                label_set_text_if_changed(s_date, date_text);
            }
        }
    }

    if (home && (runtime_changed ||
                 product.ai_phase != s_previous_ai_phase ||
                 strcmp(product.subtitle, s_previous_subtitle) != 0 ||
                 idle_stage_changed || ambient_changed || voice_state_changed)) {
        if (s_state != NULL) {
            const char *text = "小钛在这儿";
            if (s_voice_feedback[0] != '\0') {
                text = s_voice_feedback;
            } else if (remote_viewing) {
                text = "● 远程查看中";
            } else if (runtime.state == STARTER_RUNTIME_AI_CONNECTING) {
                text = "正在连接 AI";
            } else if (runtime.state == STARTER_RUNTIME_AI_ACTIVE) {
                text = phase_text(product.ai_phase);
            } else if (s_ambient_visible) {
                text = "听到一点声音…";
            } else if (idle_stage >= 2U) {
                text = "...zzZ";
            } else if (idle_stage == 1U) {
                text = "发会儿呆…";
            }
            lv_label_set_text(s_state, text);
            lv_obj_fade_in(s_state, 200, 0);
        }
        if (s_subtitle != NULL) {
            /* H5 查看不是 AI 对话；不能遗留上一段 AI 字幕。 */
            lv_label_set_text(s_subtitle, remote_viewing ? "" : product.subtitle);
            if (remote_viewing || product.subtitle[0] == '\0') {
                lv_obj_add_flag(s_subtitle, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_clear_flag(s_subtitle, LV_OBJ_FLAG_HIDDEN);
            }
            lv_obj_fade_in(s_subtitle, 200, 0);
        }
    }
    if (s_activity != NULL) {
        if (s_ambient_visible && session_idle) {
            static const char *const levels[] = {
                "", "听到轻微声音  ▂", "听到声音  ▂▄", "听到声音  ▂▄▆",
            };
            uint8_t level = media.audio_activity_level > 3U
                                ? 3U : media.audio_activity_level;
            label_set_text_if_changed(s_activity, levels[level]);
        } else {
            label_set_text_if_changed(s_activity, "");
        }
    }
    starter_media_playback_waveform(&s_playback_waveform);
    s_face_tag_active = ai_now && product.emotion_tag_present;
    s_face_default_ai = ai_now && !s_face_tag_active;
    if (s_face_tag_active) s_playback_waveform.active = false;
    const char *emotion = product.emotion;
    /* A selected local face is an idle preference, never an override of an
     * emotion supplied by the active AI session. */
    if (emotion[0] == '\0' || (ai_now && !product.emotion_tag_present) ||
        (s_prefer_local_expression && !ai_now)) {
        emotion = s_emoji_keys[s_preferences.emoji_index];
    }
    if (session_idle && s_ambient_visible) {
        emotion = media.voice_active ? "speech" : "ambient";
    } else if (session_idle && idle_stage >= 2U) {
        emotion = "sleepy";
    } else if (session_idle && idle_stage == 1U) {
        emotion = "relaxed";
    }
    static expression_animation_budget_t animation_budget;
    bool expression_urgent = strcmp(emotion, s_rendered_expression) != 0 ||
        product.ai_phase != s_previous_ai_phase ||
        s_face_default_ai != s_rendered_default_ai ||
        s_playback_waveform.active != s_rendered_waveform;
    if (home && s_page == PAGE_HOME_FACE &&
        (expression_urgent || media.audio_activity_level != s_expression_audio_level ||
         s_playback_waveform.active) &&
        expression_animation_due(&animation_budget, (uint32_t)now, expression_urgent)) {
        const int64_t expression_started_us = esp_timer_get_time();
        apply_expression(emotion, product.ai_phase, media.audio_activity_level);
        expression_elapsed_us = esp_timer_get_time() - expression_started_us;
        expression_animation_record(&animation_budget, (uint32_t)now, expression_elapsed_us);
        s_expression_audio_level = media.audio_activity_level;
        s_rendered_waveform = s_playback_waveform.active;
        s_rendered_default_ai = s_face_default_ai;
        (void)snprintf(s_rendered_expression,
                       sizeof(s_rendered_expression), "%s", emotion);
    }

    /* 无网络时产品页优先给出可执行的 AP 配网指引。 */
    if (!wifi_connected && wifi_manager_provisioning() &&
        s_page != PAGE_NETWORK && s_page != PAGE_DIAGNOSTICS && session_idle &&
        !wifi_notice_visible && !local_app) {
        s_page = PAGE_NETWORK;
        render_page();
    }
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    script_ui_apply_batch(script_requests,script_request_count,
                          product.call_incoming || product.ai_start_pending);
    script_publish_observation(&media);
#endif
    s_previous_wifi_connected = wifi_connected;
    s_previous_wifi_failed = wifi_failed;
    s_previous_runtime_state = runtime.state;
    s_previous_call_microphone_muted = product.call_microphone_muted;
#if CONFIG_IDF_TARGET_ESP32P4
    s_previous_call_camera_enabled = product.call_camera_enabled;
#endif
    s_previous_call_incoming = product.call_incoming;
    if (s_page == PAGE_DIAGNOSTICS && now >= s_diagnostics_due_ms) {
        refresh_diagnostics(now);
    }
    s_previous_ai_phase = product.ai_phase;
    if (home) {
        s_idle_persona_stage = idle_stage;
    }
    (void)snprintf(s_previous_subtitle, sizeof(s_previous_subtitle), "%s",
                   product.subtitle);
    s_previous_contact_count = product.contact_count;
    memcpy(s_previous_contacts, product.contacts, sizeof(s_previous_contacts));
    s_previous_room_phase = product.room_phase;
    s_previous_room_ptt = product.room_ptt;
    s_previous_room_online_count = product.room_online_count;
    (void)snprintf(s_previous_room_code, sizeof(s_previous_room_code), "%s",
                   product.room_code);
    (void)snprintf(s_previous_room_message, sizeof(s_previous_room_message), "%s",
                   product.room_message);

#if CONFIG_IDF_TARGET_ESP32P4
    product_video_timer_sync();
#endif
    const int64_t refresh_elapsed_us = esp_timer_get_time() - refresh_started_us;
    if (refresh_elapsed_us > PRODUCT_UI_REFRESH_SLOW_US &&
        refresh_started_us - s_ui_refresh_slow_last_us >
            PRODUCT_UI_REFRESH_LOG_INTERVAL_US) {
        s_ui_refresh_slow_last_us = refresh_started_us;
        ESP_LOGW(TAG,
                 "UI refresh slow: total=%lld us expression=%lld us page=%u "
                 "runtime=%u stages-us: queue=%lld runtime=%lld product=%lld "
                 "media=%lld view=%lld",
                 (long long)refresh_elapsed_us,
                 (long long)expression_elapsed_us,
                 (unsigned)s_page,
                 (unsigned)runtime.state,
                 (long long)(queue_finished_us - refresh_started_us),
                 (long long)(runtime_finished_us - queue_finished_us),
                 (long long)(product_finished_us - runtime_finished_us),
                 (long long)(media_finished_us - product_finished_us),
                 (long long)(refresh_elapsed_us -
                             (media_finished_us - refresh_started_us) -
                             expression_elapsed_us));
    }
}

#if !CONFIG_IDF_TARGET_ESP32P4
/* LVGL owns both callbacks. No locks, allocations or per-frame logging here.
 * S3's PSRAM -> SPI port waits for DMA inside flush_cb, so this is render +
 * synchronous transfer wall time, including preemption, NOT CPU time.
 * Pixel counts come from LVGL after dirty-area joining, not canvas capacity. */
static void (*s_previous_render_monitor)(lv_disp_drv_t *, uint32_t, uint32_t);

#if defined(CONFIG_STARTER_SCRIPT_APP) || defined(CONFIG_STARTER_LUA_APP)
enum { SCRIPT_METRIC_BUCKET_MS = 5, SCRIPT_METRIC_BUCKETS = 51 };
#if defined(CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER) && \
    configGENERATE_RUN_TIME_STATS && configUSE_TRACE_FACILITY
#define SCRIPT_LVGL_TASK_STATS
static TaskHandle_t s_script_lvgl_task;
#endif
static struct {
    uint64_t start_us, last_us, render_ms;
    uint32_t frames, intervals, pixels, max_gap_us, max_render_ms;
    uint32_t buckets[SCRIPT_METRIC_BUCKETS];
    starter_media_status_t media;
#ifdef SCRIPT_LVGL_TASK_STATS
    uint64_t task_cpu_us;
    bool task_cpu_valid;
#endif
} s_script_metrics;

static unsigned script_gap_percentile(unsigned percentile)
{
    if (!s_script_metrics.intervals) return 0;
    uint32_t remaining = (s_script_metrics.intervals * percentile + 99U) / 100U;
    for (unsigned i = 0; i < SCRIPT_METRIC_BUCKETS; ++i) {
        if (remaining <= s_script_metrics.buckets[i]) return i * SCRIPT_METRIC_BUCKET_MS;
        remaining -= s_script_metrics.buckets[i];
    }
    return (SCRIPT_METRIC_BUCKETS - 1) * SCRIPT_METRIC_BUCKET_MS;
}

#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
#include "starter_script_observation.inc"
#else
esp_err_t starter_product_script_status(bool reset_metrics)
{
    if (!lvgl_port_lock(100)) return ESP_ERR_TIMEOUT;
    const starter_media_status_t media = starter_media_status();
    uint64_t now = esp_timer_get_time();
#ifdef SCRIPT_LVGL_TASK_STATS
    /* The console and LVGL monitor serialize the handle with the LVGL lock.
     * TiRTC configurations disable collection and do not enter this path. */
    TaskStatus_t task_info = {0};
    const bool have_task = s_script_lvgl_task != NULL;
    if (have_task) vTaskGetInfo(s_script_lvgl_task, &task_info, pdFALSE, eInvalid);
#endif
    if (reset_metrics) {
        memset(&s_script_metrics, 0, sizeof(s_script_metrics));
        s_script_metrics.start_us = now;
        s_script_metrics.media = media;
#ifdef SCRIPT_LVGL_TASK_STATS
        s_script_metrics.task_cpu_us = task_info.ulRunTimeCounter;
        s_script_metrics.task_cpu_valid = have_task;
#endif
    } else {
        const unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
        char cpu_us[24] = "na";
#ifdef SCRIPT_LVGL_TASK_STATS
        /* A 32-bit ESP Timer counter can roll over within a long window. */
        const bool same_epoch = sizeof(task_info.ulRunTimeCounter) > sizeof(uint32_t) ||
                                (now >> 32) == (s_script_metrics.start_us >> 32);
        if (have_task && s_script_metrics.task_cpu_valid && same_epoch &&
            task_info.ulRunTimeCounter >= s_script_metrics.task_cpu_us) {
            snprintf(cpu_us, sizeof(cpu_us), "%llu",
                     (unsigned long long)(task_info.ulRunTimeCounter - s_script_metrics.task_cpu_us));
        }
#endif
        starter_script_status();
        printf("script-metrics wall-us=%llu lvgl-cpu-us=%s frames=%lu pixels=%lu "
               "render-wall-ms=%llu render-wall-max-ms=%lu "
               "gap-p50-ms-floor=%u gap-p95-ms-floor=%u gap-max-us=%lu "
               "internal-free=%zu internal-largest=%zu internal-boot-min=%zu "
               "call-gen=%lu played=%lu rx-drop=%lu audio-write-fail=%lu "
               "call-dma-gap-count=%lu call-dma-gap-us=%lu\n",
               (unsigned long long)(now - s_script_metrics.start_us),
               cpu_us,
               (unsigned long)s_script_metrics.frames, (unsigned long)s_script_metrics.pixels,
               (unsigned long long)s_script_metrics.render_ms, (unsigned long)s_script_metrics.max_render_ms,
               script_gap_percentile(50), script_gap_percentile(95),
               (unsigned long)s_script_metrics.max_gap_us,
               heap_caps_get_free_size(caps), heap_caps_get_largest_free_block(caps),
               heap_caps_get_minimum_free_size(caps), (unsigned long)media.generation,
               (unsigned long)(media.audio_played - s_script_metrics.media.audio_played),
               (unsigned long)(media.audio_dropped - s_script_metrics.media.audio_dropped),
               (unsigned long)(media.audio_write_failed - s_script_metrics.media.audio_write_failed),
               (unsigned long)(media.call_dma_gap_count - s_script_metrics.media.call_dma_gap_count),
               (unsigned long)(media.call_dma_gap_us - s_script_metrics.media.call_dma_gap_us));
    }
    lvgl_port_unlock();
    return ESP_OK;
}
#endif
#endif

static void product_render_monitor(lv_disp_drv_t *driver, uint32_t elapsed_ms,
                                   uint32_t pixels)
{
    static int64_t window_started_us;
    static bool window_started;
    static uint32_t refreshes, max_pixels, max_render_ms;
    static uint64_t total_pixels, total_render_ms;
    const int64_t now_us = esp_timer_get_time();
#if defined(CONFIG_STARTER_SCRIPT_APP) || defined(CONFIG_STARTER_LUA_APP)
#ifdef SCRIPT_LVGL_TASK_STATS
    if (!s_script_lvgl_task) s_script_lvgl_task = xTaskGetCurrentTaskHandle();
#endif
    if (s_script_metrics.start_us && pixels) {
        ++s_script_metrics.frames;
        s_script_metrics.pixels += pixels;
        s_script_metrics.render_ms += elapsed_ms;
        if (elapsed_ms > s_script_metrics.max_render_ms) s_script_metrics.max_render_ms = elapsed_ms;
        if (s_script_metrics.last_us) {
            uint32_t gap = now_us - s_script_metrics.last_us;
            unsigned bucket = gap / (SCRIPT_METRIC_BUCKET_MS * 1000U);
            ++s_script_metrics.buckets[LV_MIN(bucket, SCRIPT_METRIC_BUCKETS - 1U)];
            ++s_script_metrics.intervals;
            if (gap > s_script_metrics.max_gap_us) s_script_metrics.max_gap_us = gap;
        }
        s_script_metrics.last_us = now_us;
    }
#endif
    if (!window_started) {
        window_started_us = now_us;
        window_started = true;
    }
    ++refreshes;
    total_pixels += pixels;
    total_render_ms += elapsed_ms;
    if (pixels > max_pixels) max_pixels = pixels;
    if (elapsed_ms > max_render_ms) max_render_ms = elapsed_ms;
    if (now_us - window_started_us >= PRODUCT_UI_REFRESH_LOG_INTERVAL_US) {
        ESP_LOGD(TAG,
                 "UI render window: span-ms=%lld refreshes=%lu pixels=%llu "
                 "max-pixels=%lu render-ms=%llu max-render-ms=%lu",
                 (long long)((now_us - window_started_us) / 1000),
                 (unsigned long)refreshes, (unsigned long long)total_pixels,
                 (unsigned long)max_pixels, (unsigned long long)total_render_ms,
                 (unsigned long)max_render_ms);
        /* Keep adjacent windows contiguous, even if no refresh is needed. */
        window_started_us = now_us;
        refreshes = max_pixels = max_render_ms = 0U;
        total_pixels = total_render_ms = 0U;
    }
    if (s_previous_render_monitor != NULL)
        s_previous_render_monitor(driver, elapsed_ms, pixels);
}

static void product_render_probe_install(lv_disp_t *display)
{
    if (display->driver->monitor_cb == product_render_monitor) return;
    s_previous_render_monitor = display->driver->monitor_cb;
    display->driver->monitor_cb = product_render_monitor;
}
#endif

#if CONFIG_IDF_TARGET_ESP32P4
static void product_video_timer_sync(void)
{
    if (s_video_timer == NULL) return;
    bool active = s_page == PAGE_CALL && p4_video_ui_active();
    if (active == s_video_timer_running) return;
    s_video_timer_running = active;
    if (active) {
        lv_timer_resume(s_video_timer);
        lv_timer_ready(s_video_timer);
    } else {
        lv_timer_pause(s_video_timer);
        /* Release the last displayed frame once, on leaving live video. */
        p4_video_ui_tick(lv_scr_act(), false);
    }
}

/* MJPEG conversion completes in bursts while it shares PPA with camera
 * rotation. Poll video independently from the 100 ms product-state timer so
 * two ready frames in one UI period are not always collapsed into one. LVGL's
 * 30 ms display refresh remains the upper bound; an empty poll only checks the
 * bounded renderer queue and does not invalidate the screen. */
static void product_video_tick(lv_timer_t *timer)
{
    (void)timer;
    product_video_timer_sync();
    if (s_video_timer_running) p4_video_ui_tick(lv_scr_act(), true);
}
#endif

#if CONFIG_IDF_TARGET_ESP32P4 || BOARD_HAS_COLOR_LCD
static esp_err_t display_hardware_init(void)
{
#if CONFIG_IDF_TARGET_ESP32P4
    display_driver_handles_t handles = {0};
    esp_err_t ret = display_driver_init(&handles);
    s_display = handles.display;
    return ret;
#else
    ESP_RETURN_ON_ERROR(szpi_board_display_init(&s_board_display), TAG, "board display");
    s_lcd_io = s_board_display.io;
    s_lcd_panel = s_board_display.panel;
    s_touch = s_board_display.touch;
    return ESP_OK;
#endif
}

#if !CONFIG_IDF_TARGET_ESP32P4
static esp_err_t start_lvgl_port(void)
{
    /*
     * Port initialization is shared across full and light registration.
     * Keeping it alive permits retrying with a stripe buffer.
     */
    const lvgl_port_cfg_t port = {
        .task_priority = PRODUCT_UI_TASK_PRIORITY,
        .task_stack = PRODUCT_UI_TASK_STACK_BYTES,
        .task_affinity = PRODUCT_UI_TASK_CORE,
        .task_max_sleep_ms = 100,
        /* Rendering owns no DMA buffers and runs independently of the flash
         * persistence path, so its long-lived stack belongs in PSRAM. */
        .task_stack_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
        .timer_period_ms = 5,
    };
    return lvgl_port_init(&port);
}

static esp_err_t light_lvgl_init(void)
{
    const lvgl_port_display_cfg_t display = {
        .io_handle = s_lcd_io,
        .panel_handle = s_lcd_panel,
        .buffer_size = LCD_H_RES * LCD_DRAW_LINES,
        .hres = LCD_H_RES,
        .vres = LCD_V_RES,
        .rotation = {.swap_xy = LCD_SWAP_XY,
                     .mirror_x = LCD_MIRROR_X, .mirror_y = LCD_MIRROR_Y},
        .flags = {.buff_dma = true},
    };
    s_display = lvgl_port_add_disp(&display);
    if (s_display == NULL) return ESP_ERR_NO_MEM;
    if (!lvgl_port_lock(1000)) return ESP_ERR_TIMEOUT;
    lv_obj_t *screen = lv_disp_get_scr_act(s_display);
    lv_obj_set_style_bg_color(screen, lv_color_black(), 0);
    lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    for (unsigned i = 0; i < sizeof(s_light_labels) / sizeof(s_light_labels[0]); ++i) {
        s_light_labels[i] = lv_label_create(screen);
        if (s_light_labels[i] == NULL) {
            lvgl_port_unlock();
            return ESP_ERR_NO_MEM;
        }
        lv_obj_set_style_text_font(s_light_labels[i], &XIAOTAI_PRODUCT_FONT, 0);
        lv_obj_set_style_text_color(s_light_labels[i], lv_color_white(), 0);
        lv_obj_set_pos(s_light_labels[i], 1, i * XIAOTAI_PRODUCT_FONT_SIZE);
        lv_label_set_text_static(s_light_labels[i], "");
    }
    lv_timer_t *tick = lv_timer_create(reduced_product_tick, 100, NULL);
    lvgl_port_unlock();
    return tick == NULL ? ESP_ERR_NO_MEM : ESP_OK;
}
#endif

static esp_err_t lvgl_init(void)
{
#if !CONFIG_IDF_TARGET_ESP32P4
    /*
     * The LCKFB ST7789 reference uses a complete canvas in PSRAM and sends
     * it in bounded SPI chunks. Keep this shared S3 buffering policy.
     * A two-buffer, 10-line render canvas caused intermittent incomplete
     * invalidated areas here: LVGL's objects were valid, but one eye's dirty
     * rectangle was not consistently committed to the panel.  Keep the full
     * scene coherent in one PSRAM buffer; SPI DMA still transfers only ten
     * lines at a time, so this costs memory rather than frame latency.
     */
    const lvgl_port_display_cfg_t display = {
        .io_handle = s_lcd_io,
        .panel_handle = s_lcd_panel,
        .buffer_size = LCD_H_RES * LCD_V_RES,
        .double_buffer = false,
        .trans_size = LCD_H_RES * LCD_DRAW_LINES,
        .hres = LCD_H_RES,
        .vres = LCD_V_RES,
        .monochrome = false,
        /* The port reapplies these values during registration and rotation.
         * Use the same board geometry as panel and touch initialization. */
        .rotation = {.swap_xy = LCD_SWAP_XY,
                     .mirror_x = LCD_MIRROR_X, .mirror_y = LCD_MIRROR_Y},
        .flags = {.buff_dma = false, .buff_spiram = true},
    };
    s_display = lvgl_port_add_disp(&display);
    if (s_display == NULL) {
        return ESP_ERR_NO_MEM;
    }
    const lvgl_port_touch_cfg_t touch = {.disp = s_display, .handle = s_touch};
    s_lvgl_touch = lvgl_port_add_touch(&touch);
    if (s_lvgl_touch == NULL) {
        return ESP_ERR_NO_MEM;
    }
#endif
    if (!lvgl_port_lock(1000)) {
        return ESP_ERR_TIMEOUT;
    }
#if !CONFIG_IDF_TARGET_ESP32P4
    product_render_probe_install(s_display);
#endif
#if defined(CONFIG_STARTER_SCRIPT_APP) || defined(CONFIG_STARTER_LUA_APP)
    (void)lv_timer_create(script_page_tick, 33, NULL);
#endif
    /* The screen survives page rebuilds; lv_obj_clean removes children only.
     * Re-registering here on every render wraps LVGL's 6-bit event count. */
    lv_obj_add_event_cb(lv_scr_act(), on_screen_event, LV_EVENT_ALL, NULL);
#if CONFIG_IDF_TARGET_ESP32P4
    render_page();
    s_video_timer = lv_timer_create(product_video_tick, PRODUCT_VIDEO_TICK_MS, NULL);
    if (s_video_timer == NULL) {
        lvgl_port_unlock();
        return ESP_ERR_NO_MEM;
    }
    lv_timer_pause(s_video_timer);
#endif
#if CONFIG_IDF_TARGET_ESP32P4
    (void)lv_timer_create(product_tick, 100, NULL);
#else
    if (lv_timer_create(product_tick, 100, NULL) == NULL) {
        lvgl_port_unlock();
        return ESP_ERR_NO_MEM;
    }
    render_page();
#endif
#ifdef CONFIG_STARTER_AQUARIUM
    (void)lv_timer_create(aqua_ui_timer,33,NULL);
#endif
#if CONFIG_IDF_TARGET_ESP32P4
    if (s_call_ring_task == NULL &&
        xTaskCreate(call_ring_task, "call_ring", 4096, NULL, 4,
                    &s_call_ring_task) != pdPASS) {
        lvgl_port_unlock();
        return ESP_ERR_NO_MEM;
    }
#endif
    lvgl_port_unlock();
    return ESP_OK;
}

#if !CONFIG_IDF_TARGET_ESP32P4
static void unregister_s3_view(void)
{
    if (s_lvgl_touch != NULL) {
        lvgl_port_remove_touch(s_lvgl_touch);
        s_lvgl_touch = NULL;
    }
    memset(s_light_labels, 0, sizeof(s_light_labels));
    if (s_display != NULL) {
        lvgl_port_remove_disp(s_display);
        s_display = NULL;
    }
}

static void start_s3_display(void)
{
    if (!BOARD_HAS_COLOR_LCD) return;
    esp_err_t err = display_hardware_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "display unavailable: %s", esp_err_to_name(err));
        return;
    }
    const starter_s3_display_capabilities_t caps = {
        .width = LCD_H_RES,
        .height = LCD_V_RES,
        .bits_per_pixel = LCD_COLOR_BITS,
        .stripe_rows = LCD_DRAW_LINES,
        .touch = s_touch != NULL,
        .canvas_pixel_budget = LCD_CANVAS_PIXEL_BUDGET,
    };
    starter_s3_display_mode_t mode = starter_s3_display_mode(&caps);
    if (mode != S3_DISPLAY_HEADLESS) {
        err = start_lvgl_port();
        if (err == ESP_OK) {
            /* No refresh or SPI flush can race the initial registrations and
             * rollback. The port lock is recursive for the view initializers. */
            if (lvgl_port_lock(1000)) {
                if (mode == S3_DISPLAY_FULL) {
                    s_display_mode = S3_DISPLAY_FULL;
                    err = lvgl_init();
                    if (err == ESP_OK) {
                        lvgl_port_unlock();
                        return;
                    }
                    ESP_LOGW(TAG, "full display unavailable: %s", esp_err_to_name(err));
                    unregister_s3_view();
                }
                szpi_board_display_release_touch(&s_board_display);
                s_touch = NULL;
                s_display_mode = S3_DISPLAY_LIGHT;
                err = light_lvgl_init();
                if (err == ESP_OK) {
                    lvgl_port_unlock();
                    return;
                }
                unregister_s3_view();
                lvgl_port_unlock();
            } else {
                err = ESP_ERR_TIMEOUT;
            }
            (void)lvgl_port_deinit();
        }
    } else {
        err = ESP_ERR_NOT_SUPPORTED;
    }
    s_display_mode = S3_DISPLAY_HEADLESS;
    szpi_board_display_deinit(&s_board_display);
    s_lcd_io = NULL;
    s_lcd_panel = NULL;
    s_touch = NULL;
    ESP_LOGW(TAG, "display disabled after setup: %s", esp_err_to_name(err));
}
#endif
#endif /* Color display setup */

#if defined(CONFIG_STARTER_SCRIPT_APP) || defined(CONFIG_STARTER_LUA_APP)
static void init_script_ui(void)
{
#ifdef CONFIG_STARTER_AQUARIUM_LUA_ONLY
    esp_err_t status = starter_script_init(starter_aquarium_seed_save);
#else
    esp_err_t status = starter_script_init(NULL);
#endif
    if (status != ESP_OK)
        ESP_LOGW(TAG, "script apps unavailable: %s", esp_err_to_name(status));
    atomic_store_explicit(&s_script_ui_ready, status == ESP_OK, memory_order_release);
}
#endif

esp_err_t starter_product_start(void)
{
    if (s_started) {
        return ESP_OK;
    }
    if (s_ai_ack_queue == NULL) {
        s_ai_ack_queue = xQueueCreate(1, sizeof(ai_ack_t));
        if (s_ai_ack_queue == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (s_voice_queue == NULL) {
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
        s_voice_queue = xQueueCreate(PRODUCT_VOICE_QUEUE_LENGTH,sizeof(product_ui_event_t));
#else
        s_voice_queue = xQueueCreate(PRODUCT_VOICE_QUEUE_LENGTH,sizeof(starter_voice_result_t));
#endif
        ESP_RETURN_ON_FALSE(s_voice_queue != NULL, ESP_ERR_NO_MEM, TAG,
                            "voice intent queue");
    }
#if CONFIG_IDF_TARGET_ESP32P4
    ESP_RETURN_ON_ERROR(display_hardware_init(), TAG, "display hardware");
    preferences_load();
    ESP_RETURN_ON_ERROR(lvgl_init(), TAG, "product UI");
#if defined(CONFIG_STARTER_SCRIPT_APP) || defined(CONFIG_STARTER_LUA_APP)
    init_script_ui();
#endif
#else
    preferences_load();
    if (s_call_ring_task == NULL &&
        xTaskCreate(call_ring_task, "call_ring", 4096, NULL, 4,
                    &s_call_ring_task) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
#if BOARD_HAS_COLOR_LCD
    start_s3_display();
#endif
#if defined(CONFIG_STARTER_SCRIPT_APP) || defined(CONFIG_STARTER_LUA_APP)
    if (s_display_mode == S3_DISPLAY_FULL) init_script_ui();
#endif
    if (s_display_mode == S3_DISPLAY_HEADLESS) {
        s_text_display = xiaotai_board_text_display();
        if (s_text_display != NULL) {
            esp_err_t err = s_text_display->start();
            if (err == ESP_OK) {
                s_display_mode = S3_DISPLAY_OLED_TEXT;
            } else {
                ESP_LOGW(TAG, "text display unavailable: %s", esp_err_to_name(err));
            }
        }
#if BOARD_HAS_COLOR_LCD
    } else {
        starter_runtime_set_screen_size(LCD_H_RES, LCD_V_RES);
#endif
    }
    if (s_display_mode != S3_DISPLAY_FULL && s_display_mode != S3_DISPLAY_LIGHT) {
        if (xTaskCreateWithCaps(headless_product_task, "voice_intents",
                               6144, NULL, 4, NULL,
                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
            if (s_display_mode == S3_DISPLAY_OLED_TEXT) {
                s_text_display->stop();
                s_display_mode = S3_DISPLAY_HEADLESS;
            }
            return ESP_ERR_NO_MEM;
        }
    }
#endif
    s_last_interaction_ms = monotonic_ms();
    s_hint_due_ms = s_last_interaction_ms + PRODUCT_HINT_FIRST_MS;
    backlight_set(true);
    s_started = true;
#if CONFIG_IDF_TARGET_ESP32P4
    ESP_LOGI(TAG, "XiaoTai P4 UI ready: %ux%u touch, audio/video contacts, sleep=%s",
             (unsigned)display_driver_width(),
             (unsigned)display_driver_height(),
             s_sleep_names[s_preferences.sleep_index]);
#else
    ESP_LOGI(TAG,
             "S3 interaction ready: presentation=%s",
             s_display_mode == S3_DISPLAY_FULL ? "full" :
             s_display_mode == S3_DISPLAY_LIGHT ? "light" :
             s_display_mode == S3_DISPLAY_OLED_TEXT ? "oled-text" : "headless");
#endif
    return ESP_OK;
}

bool starter_product_full_ui_available(void)
{
#if CONFIG_IDF_TARGET_ESP32P4
    return s_started;
#else
    return s_started && s_display_mode == S3_DISPLAY_FULL;
#endif
}

esp_err_t starter_product_submit_voice(const starter_voice_result_t *result)
{
    if (result == NULL || result->intent <= STARTER_VOICE_INTENT_NONE ||
        result->intent > STARTER_VOICE_INTENT_CALL_CONTACT_REMOTE) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_started || s_voice_queue == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
    const product_ui_event_t event={.voice=*result};
    return xQueueSend(s_voice_queue,&event,0)==pdTRUE
#else
    return xQueueSend(s_voice_queue, result, 0) == pdTRUE
#endif
               ? ESP_OK : ESP_ERR_TIMEOUT;
}
