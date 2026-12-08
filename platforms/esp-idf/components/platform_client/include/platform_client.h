#ifndef PLATFORM_CLIENT_H
#define PLATFORM_CLIENT_H

/**
 * @file platform_client.h
 * @brief ThingConnect 服务发现、设备鉴权、业务 HTTP 和 MQTT 信令。
 *
 * 本模块隐藏签名、token 和 MQTT topic 细节。组合根只在加载配置和启动本模块
 * 时传入设备密钥；正常业务模块不持有设备密钥或 bearer token。首次绑定是
 * 同步流程，正常业务 HTTP 通过固定队列异步执行。
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 可由异步请求路由的产品服务。 */
typedef enum {
    PLATFORM_SERVICE_DEVICE = 0,
    PLATFORM_SERVICE_AI,
    PLATFORM_SERVICE_CALL,
    PLATFORM_SERVICE_VOIP,
    PLATFORM_SERVICE_RECOGNITION,
} platform_service_t;

typedef struct {
    const char *device_id;     /**< 已绑定设备 ID。 */
    const char *device_secret; /**< 设备密钥，模块内部用于签名。 */
    const char *client_id;     /**< MQTT/TiRTC 客户端标识。 */
    const char *mac_address;   /**< STA MAC 字符串。 */
    const char *discovery_url; /**< 服务发现入口，NULL 使用默认值。 */
} platform_client_config_t;

/**
 * 播放服务端生成的 8 kHz、单声道、signed 16-bit little-endian PCM。
 * pcm 仅在回调期间有效；回调运行在绑定工作任务中，可以阻塞到播放完成。
 */
typedef esp_err_t (*platform_verification_prompt_callback_t)(
    const int16_t *pcm,
    size_t sample_count,
    void *user_data);

/** 首次绑定或服务端解绑后重绑的输入。 */
typedef struct {
    const char *mac_address;          /**< 设备指纹。 */
    const char *existing_device_id;   /**< 重绑时提供；首次绑定传 NULL。 */
    const char *existing_device_secret; /**< 必须与 existing_device_id 同时提供。 */
    const char *discovery_url;        /**< NULL 使用默认发现入口。 */
    unsigned timeout_seconds;         /**< 等待 auth_grant 的上限；0 跟随服务端验证码期限。 */
    platform_verification_prompt_callback_t prompt_callback; /**< NULL 不播报。 */
    void (*prompt_cancel_callback)(void *user_data); /**< ACK confirmed; nonblocking audio cancellation. */
    void *prompt_user_data;           /**< 原样传给 prompt_callback。 */
} platform_provision_config_t;

/** 绑定完成后由调用者持久化，结构内容不会由模块自动写入 NVS。 */
typedef struct {
    char device_id[65];
    char device_secret[257];
} platform_provision_result_t;

/** Discover services before TiRTC bootstrap and copy the returned tirtc-srv. */
esp_err_t platform_client_discover_tirtc_endpoint(const char *discovery_url,
                                                   char *output, size_t capacity);

/**
 * 异步 HTTP 结果；传输失败时 body 为 NULL，其他情况下只在回调期间有效。
 */
typedef void (*platform_response_callback_t)(const char *body, void *user_data);

/** MQTT 信令回调；json 只在回调期间有效，保留时必须复制。 */
typedef void (*platform_signal_callback_t)(const char *json,
                                           size_t length,
                                           void *user_data);

/**
 * 永久 MQTT 已连接且 HTTP 请求循环可用时通知一次。每次 MQTT 重连都会再次
 * 通知，供上层重新上报依赖在线状态的媒体能力；回调必须立即返回。
 */
typedef void (*platform_online_callback_t)(void *user_data);

/**
 * 完成服务发现、签名设备登录和永久 MQTT。为了降低 TiRTC TLS 启动峰值，
 * 本函数不创建另一份大栈；TiRTC 启动成功后由调用者进入请求循环。
 * 函数执行网络 I/O，必须在 app_main 之外的工作任务调用；重复调用安全。
 */
/* Bounded discovery/login only: no persistent MQTT or request worker. */
esp_err_t platform_client_check_identity(const platform_client_config_t *config);
esp_err_t platform_client_start(const platform_client_config_t *config);

/**
 * 把当前调用任务转为永久 HTTP/心跳循环；只在 TiRTC 启动成功后调用。
 * 正常情况下不返回，初始化 PSRAM 请求池失败时返回错误。
 */
esp_err_t platform_client_run_request_loop(void);

/**
 * 上报设备指纹、显示验证码、使用临时 MQTT 等待 auth_grant 并发送 ACK。
 * 该函数阻塞至成功、失败或超时，只能在工作任务调用。已有凭证用于服务端
 * 解绑后的签名重绑；首次绑定将两个 existing 字段都设为 NULL。
 */
esp_err_t platform_client_provision(const platform_provision_config_t *config,
                                    platform_provision_result_t *result);

/** 以下查询返回模块当前瞬时状态。 */
bool platform_client_ready(void);
bool platform_client_mqtt_connected(void);
bool platform_client_provisioning(void);
/* True from the first unbound provisioning attempt until credentials have
 * been delivered. Unlike provisioning(), this remains true between retries. */
bool platform_client_binding_required(void);

/** Returns true after an SNTP synchronization callback in this boot. */
bool platform_client_clock_synchronized(void);

/**
 * TiRTC 外连在 ESP32-S3 上需要一块较大的连续内部堆。外连提交前可短暂停止
 * 永久 MQTT，连接回调到达后恢复；HTTP 请求池和设备凭证不受影响。
 */
esp_err_t platform_client_suspend_mqtt_for_realtime(void);
esp_err_t platform_client_resume_mqtt_after_realtime(void);

/** 仅绑定等待期间返回验证码，否则返回空字符串；返回值由模块持有。 */
const char *platform_client_verification_code(void);
unsigned platform_client_verification_seconds_left(void);

/**
 * json_body 为 NULL 时发送 GET，否则发送 POST。请求复制进固定队列后立即返回；
 * callback 在平台请求任务中执行，body 只在 callback 返回前有效。
 */
esp_err_t platform_client_request(platform_service_t service,
                                  const char *path,
                                  const char *json_body,
                                  platform_response_callback_t callback,
                                  void *user_data);
esp_err_t platform_client_request_timeout(platform_service_t service,
                                          const char *path,
                                          const char *json_body,
                                          unsigned timeout_ms,
                                          platform_response_callback_t callback,
                                          void *user_data);

/** Recognition worker only; bearer stays private. Bounded, cancellable binary I/O.
 * prefix/PCM/suffix form a multipart POST; NULL prefix selects GET.
 * response belongs to caller; length is binary-safe. Redirects are disabled.
 */
esp_err_t platform_client_recognition_transfer(const char *path,
    const char *prefix, const void *pcm, size_t pcm_bytes, const char *suffix,
    void *response, size_t capacity, size_t *length, int *status,
    bool (*cancelled)(void));

/** 注册永久 MQTT 的信令消费者；应在 platform_client_start() 前调用。 */
void platform_client_set_signal_handler(platform_signal_callback_t callback,
                                        void *user_data);

/** 注册 MQTT 上线通知消费者；应在 platform_client_start() 前调用。 */
void platform_client_set_online_handler(platform_online_callback_t callback,
                                        void *user_data);

#ifdef __cplusplus
}
#endif

#endif
