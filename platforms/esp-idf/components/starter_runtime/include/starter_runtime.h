#ifndef STARTER_RUNTIME_H
#define STARTER_RUNTIME_H

/**
 * @file starter_runtime.h
 * @brief H5 与 AI 共用媒体资源的会话状态机。
 *
 * 本模块隐藏 token 获取、WHIP 建连、AI JSON-RPC 握手、超时和迟到回调过滤。
 * 所有状态变化都在一个 FreeRTOS 任务内串行执行；调用者只投递意图并读取快照。
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "xiaotai_runtime.h"
#define STARTER_AI_SUBTITLE_SIZE 193
#ifdef CONFIG_STARTER_AQUARIUM
#include "xiaotai_aquarium.h"
typedef enum {
    STARTER_AQUARIUM_OPEN, STARTER_AQUARIUM_CLOSE, STARTER_AQUARIUM_VISIT,
    STARTER_AQUARIUM_ACCEPT, STARTER_AQUARIUM_REJECT, STARTER_AQUARIUM_RETURN,
    STARTER_AQUARIUM_MIC, STARTER_AQUARIUM_FEED, STARTER_AQUARIUM_CANCEL
} starter_aquarium_action_t;
esp_err_t starter_runtime_aquarium_action(starter_aquarium_action_t action, uint8_t argument);
/** Display the specified established device voice call through the local aquarium. */
esp_err_t starter_runtime_aquarium_follow_call(uint32_t generation);
esp_err_t starter_runtime_aquarium_decision(bool accept, uint32_t approval_generation);
esp_err_t starter_runtime_aquarium_microphone(uint32_t visit_generation, bool mute_only);
#ifdef CONFIG_STARTER_LUA_APP
esp_err_t starter_runtime_aquarium_set_mic(uint32_t visit_generation, bool on);
esp_err_t starter_runtime_aquarium_leave(uint32_t visit_generation);
esp_err_t starter_runtime_aquarium_cancel(uint32_t outgoing_generation);
bool starter_runtime_aquarium_contact_names(char names[8][32], unsigned *count);
#endif
void starter_runtime_aquarium_foreground(bool visible);
bool starter_runtime_aquarium_snapshot(aquarium_view_t *view);
typedef enum {
    STARTER_AQUARIUM_AI_NONE,
    STARTER_AQUARIUM_AI_BUSY,
    STARTER_AQUARIUM_AI_MUTED,
    STARTER_AQUARIUM_AI_UNAVAILABLE,
    STARTER_AQUARIUM_AI_FAILED,
} starter_aquarium_ai_feedback_t;
esp_err_t starter_runtime_aquarium_ai_start(void);
esp_err_t starter_runtime_aquarium_ai_stop(uint32_t generation);
uint32_t starter_runtime_aquarium_ai_owner(void);
starter_aquarium_ai_feedback_t starter_runtime_aquarium_ai_feedback(void);
/** Nonblocking read. False leaves the caller's cursor and text unchanged. */
bool starter_runtime_aquarium_caption(uint32_t generation, uint32_t *sequence, uint32_t *segment,
                                      char text[STARTER_AI_SUBTITLE_SIZE]);
#if defined(CONFIG_STARTER_SCRIPT_APP) || defined(CONFIG_STARTER_LUA_APP)
bool starter_runtime_aquarium_script_read(uint32_t generation, const char id[6], int32_t *value);
void starter_runtime_aquarium_script_write(uint32_t generation, const char id[6], int32_t value);
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
typedef struct {
    uint32_t sequence,entry,package,session;
} starter_aquarium_script_scope_t;
/* ESP_OK is local admission only. Neither API acknowledges peer delivery. */
void starter_runtime_aquarium_script_mount(uint32_t entry,uint32_t package,uint32_t first_sequence);
esp_err_t starter_runtime_aquarium_script_offer(uint32_t generation,const char id[6],int32_t value,
    starter_aquarium_script_scope_t scope,uint64_t deadline_us);
bool starter_runtime_aquarium_script_receipt(starter_aquarium_script_scope_t scope,
                                             uint32_t ticket,bool *applied);
#endif
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Public ESP snapshots use the product runtime's canonical state values. */
typedef xiaotai_runtime_state_t starter_runtime_state_t;
#define STARTER_RUNTIME_WAITING XIAOTAI_STATE_WAITING
#define STARTER_RUNTIME_H5_ACTIVE XIAOTAI_STATE_STREAM_ACTIVE
#define STARTER_RUNTIME_AI_CONNECTING XIAOTAI_STATE_AI_CONNECTING
#define STARTER_RUNTIME_AI_ACTIVE XIAOTAI_STATE_AI_ACTIVE
#define STARTER_RUNTIME_CALL_INCOMING XIAOTAI_STATE_CALL_INCOMING
#define STARTER_RUNTIME_CALL_CONNECTING XIAOTAI_STATE_CALL_CONNECTING
#define STARTER_RUNTIME_CALL_ACTIVE XIAOTAI_STATE_CALL_ACTIVE
#define STARTER_RUNTIME_ROOM_CONNECTING XIAOTAI_STATE_ROOM_CONNECTING
#define STARTER_RUNTIME_ROOM_ACTIVE XIAOTAI_STATE_ROOM_ACTIVE

typedef enum {
    STARTER_CONTACT_DEVICE = 0,
    STARTER_CONTACT_WECHAT,
} starter_contact_source_t;

#define STARTER_PRODUCT_CONTACTS_MAX 8

typedef struct {
    starter_contact_source_t source;
    bool has_remark;
    bool online; /**< 只对 device 有意义；微信联系人不得伪造在线状态。 */
    char id[65];
    char name[65];
    char wx_app_id[65];
    char wx_model_id[65];
} starter_product_contact_t;
#ifdef CONFIG_STARTER_AQUARIUM
#ifdef CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM
esp_err_t starter_runtime_aquarium_script_control(starter_aquarium_action_t action,uint32_t handle,
    bool enabled,const starter_product_contact_t *target,starter_aquarium_script_scope_t scope,
    uint32_t ticket,uint64_t deadline_us);
#endif
esp_err_t starter_runtime_aquarium_visit_target(const starter_product_contact_t *target);
esp_err_t starter_runtime_aquarium_feed_at(uint16_t x,uint16_t y);
#endif

typedef struct {
    starter_runtime_state_t state; /**< 当前公开状态。 */
    uint32_t session_generation;   /**< 每次业务会话递增，用于过滤 HTTP 响应。 */
    uint32_t connection_generation; /**< TiRTC 连接代次，0 表示无连接。 */
    int last_error;                /**< 最近一次结束原因，0 表示正常结束。 */
    uint32_t stack_high_water_bytes; /**< 状态任务历史最小剩余栈，单位字节。 */
} starter_runtime_status_t;

#define STARTER_DIAGNOSTIC_EVENTS 8
typedef struct {
    uint32_t at_ms;
    uint32_t session;
    int value;
    char label[32]; /**< Fixed event label; never user text, identifiers or tokens. */
} starter_diagnostic_event_t;
typedef struct {
    unsigned count;
    starter_diagnostic_event_t events[STARTER_DIAGNOSTIC_EVENTS]; /**< Oldest first. */
} starter_runtime_diagnostics_t;
void starter_runtime_diagnostics(starter_runtime_diagnostics_t *out);

typedef enum {
    STARTER_AI_UI_IDLE = 0,
    STARTER_AI_UI_LISTENING,
    STARTER_AI_UI_THINKING,
    STARTER_AI_UI_SPEAKING,
} starter_ai_ui_phase_t;

typedef enum {
    STARTER_ROOM_NONE = 0,
    STARTER_ROOM_ASSIGNED,
    STARTER_ROOM_CONNECTING,
    STARTER_ROOM_JOINED,
    STARTER_ROOM_ERROR,
} starter_room_ui_phase_t;

#define STARTER_ROOM_MEMBERS_MAX 8
typedef struct {
    char id[65];
    bool self;
    bool speaking;
} starter_room_member_t;

/** 面向屏幕的有界快照；字幕最多两行显示，完整历史由上层自行持久化。 */
typedef struct {
    starter_ai_ui_phase_t ai_phase;
    bool ai_start_pending; /**< 用户已请求 AI，正在等待平台和 TiRTC 就绪。 */
    bool caption_is_ai;
    bool caption_final;
    char subtitle[STARTER_AI_SUBTITLE_SIZE];
#ifdef CONFIG_STARTER_AQUARIUM
    uint32_t caption_sequence, caption_generation, caption_segment;
#endif
    char emotion[16];
    bool emotion_tag_present;
    bool call_incoming;
    bool call_wechat;
    bool call_microphone_muted;
    bool call_video;
    bool call_camera_enabled;
    uint8_t contact_count;
    uint32_t contact_guide_sequence; /**< Empty physical quick-call entry. */
    char call_peer[65];
    char call_result[33];
    bool wechat_contacts_checked;
    uint8_t wechat_contact_count;
    starter_room_ui_phase_t room_phase;
    bool room_password_set;
    bool room_ptt;
    uint8_t room_online_count;
    uint8_t room_member_count;
    char room_code[7];
    char room_message[49];
    starter_room_member_t room_members[STARTER_ROOM_MEMBERS_MAX];
    starter_product_contact_t contacts[STARTER_PRODUCT_CONTACTS_MAX];
} starter_runtime_product_snapshot_t;

/** Small on-demand face diagnostic; no subtitle/contact data or task scanning. */
typedef struct {
    starter_ai_ui_phase_t ai_phase;
    bool emotion_tag_present;
    char emotion[16];
    bool valid; /**< False when the product snapshot lock was unavailable. */
} starter_runtime_face_snapshot_t;

starter_runtime_face_snapshot_t starter_runtime_face_snapshot(void);

/**
 * 创建状态任务并注册平台/TiRTC 回调。必须在 platform_client_start() 和
 * starter_tirtc_start() 前完成；重复调用安全。
 */
esp_err_t starter_runtime_start(const char *device_id);

/**
 * 在 TiRTC 已完成启动、MQTT 尚未创建前保留下一次外连所需的连续内部堆。
 * 连接门禁会在销毁 MQTT 后立即释放该块；调用方仅在启动编排阶段调用一次。
 */
esp_err_t starter_runtime_arm_external_connect_reserve(void);

/** 非阻塞请求启动 AI 对讲；返回值只表示事件是否成功入队。 */
esp_err_t starter_runtime_ai_start(void);
esp_err_t starter_runtime_ai_start_from_wake(uint32_t wake_token);

/** 非阻塞请求结束 AI 对讲；返回值只表示事件是否成功入队。 */
esp_err_t starter_runtime_ai_stop(void);

/** Physical main-key gesture; the runtime resolves its current business state. */
esp_err_t starter_runtime_main_key(bool double_click);
#ifdef CONFIG_STARTER_DUAL_SCRIPT_APP
unsigned starter_runtime_take_script_key(void);
uint32_t starter_runtime_script_ai_owner(void);
esp_err_t starter_runtime_script_ai_start(void);
esp_err_t starter_runtime_script_ai_stop(uint32_t generation);
#endif

/** 联系人同步与呼叫控制，均只把意图投递给统一状态任务。 */
esp_err_t starter_runtime_contacts_refresh(void);
esp_err_t starter_runtime_wechat_quick_call(void);
/* Explicit UI selections retain the identity that was actually displayed. */
esp_err_t starter_runtime_call_target(const starter_product_contact_t *contact, bool video);
esp_err_t starter_runtime_call_contact(uint8_t index);
esp_err_t starter_runtime_call_contact_video(uint8_t index);
#if CONFIG_IDF_TARGET_ESP32P4
esp_err_t starter_runtime_call_set_camera_enabled(uint32_t session_generation, bool enabled);
#endif
esp_err_t starter_runtime_call_accept(void);
esp_err_t starter_runtime_accept_from(starter_contact_source_t source);
esp_err_t starter_runtime_dial_named(starter_contact_source_t source, const char *name);
typedef struct {
    bool incoming, wechat, ptt;
    starter_room_ui_phase_t room_phase;
    unsigned members, online;
    char room_code[7];
} starter_service_status_t;
bool starter_runtime_service_status(starter_service_status_t *out);

#if CONFIG_IDF_TARGET_ESP32S3
/* Set the color display geometry before starting the runtime. */
void starter_runtime_set_screen_size(uint16_t width, uint16_t height);
#endif
esp_err_t starter_runtime_call_reject(void);
esp_err_t starter_runtime_call_hangup(void);
esp_err_t starter_runtime_call_set_microphone_muted(bool muted);

/** 多人对讲控制；房间号固定 6 位，密码为空或 4 位数字。 */
/* Foreground room UI owns local media; false preserves platform assignment. */
esp_err_t starter_runtime_room_set_foreground(bool active);
esp_err_t starter_runtime_room_refresh(void);
esp_err_t starter_runtime_room_create(const char *password);
esp_err_t starter_runtime_room_join(const char *room_code, const char *password);
esp_err_t starter_runtime_room_leave(void);
esp_err_t starter_runtime_room_ptt(bool pressed);

/** Cheap atomic state reads for UI/control paths. Does not scan the task stack;
 * stack_high_water_bytes is zero (not measured). */
starter_runtime_status_t starter_runtime_status_snapshot(void);

/** Explicit diagnostics, including a task stack scan. Not for periodic UI work. */
starter_runtime_status_t starter_runtime_status(void);

/** 复制当前 AI 字幕/阶段；内部使用互斥量，不返回运行时持有的指针。 */
starter_runtime_product_snapshot_t starter_runtime_product_snapshot(void);

/** Copies the immutable, provisioned device ID for product diagnostics. */
esp_err_t starter_runtime_ota_check(void);
void starter_runtime_copy_device_id(char *out, size_t out_size);

/** 返回用于日志和串口状态输出的静态状态名称。 */
const char *starter_runtime_state_name(starter_runtime_state_t state);

#ifdef __cplusplus
}
#endif

#endif
