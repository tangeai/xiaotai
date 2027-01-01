// SPDX-License-Identifier: MIT
#pragma once
/* ④a 云服务接口 v5。下文 OK、FAIL 分别指 XIAOTAI_OK、XIAOTAI_FAIL，
 * 其他错误名省略 XIAOTAI_ERR_ 前缀。 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct xiaotai_cloud_service_session xiaotai_cloud_service_session;
typedef struct { char device_id[65], device_key[257]; } xiaotai_cloud_service_identity;

/* 会话创建时指定本地 RTC 视频接收池策略。只影响本地接收缓冲，
 * 不改变视频上行能力、设备 profile 的编解码声明或线上字段。
 * DEFAULT 沿用场景判断，三个场景均明确无视频时才省略接收池。
 * DISABLED 仅供明确不接收视频的会话使用，即使场景编码为 UNKNOWN
 * 也不分配接收池。其余值按 DEFAULT 处理。 */
enum {
    XIAOTAI_CLOUD_SERVICE_RTC_VIDEO_RX_POOL_DEFAULT = 0,
    XIAOTAI_CLOUD_SERVICE_RTC_VIDEO_RX_POOL_DISABLED = 1
};
typedef struct {
    char override_base[247], builtin_url[256];
    uint32_t http_ms, bind_budget_ms, cleanup_margin_ms;
    uint8_t rtc_video_rx_pool; /* XIAOTAI_CLOUD_SERVICE_RTC_VIDEO_RX_POOL_* */
} xiaotai_cloud_service_session_options;
typedef struct { xiaotai_cloud_service_identity identity; char fingerprint[18]; } xiaotai_cloud_service_login_fields;
typedef struct { char fingerprint[18]; const xiaotai_cloud_service_identity *identity; } xiaotai_cloud_service_report_fields;
typedef struct { uint64_t opaque[2]; } xiaotai_cloud_service_grant_ref;
typedef struct xiaotai_cloud_service_access_ref {
    uint64_t opaque[2];
} xiaotai_cloud_service_access_ref;
typedef struct { xiaotai_cloud_service_access_ref ref; uint32_t heartbeat_s; } xiaotai_cloud_service_access;
typedef enum {
    XIAOTAI_CLOUD_SERVICE_PROFILE_OMIT = 0,
    XIAOTAI_CLOUD_SERVICE_PROFILE_CLEAR,
    XIAOTAI_CLOUD_SERVICE_PROFILE_REPLACE
} xiaotai_cloud_service_profile_op;
typedef enum {
    XIAOTAI_CLOUD_SERVICE_CODEC_UNKNOWN = 0,
    XIAOTAI_CLOUD_SERVICE_CODEC_NONE,
    XIAOTAI_CLOUD_SERVICE_CODEC_PCMA,
    XIAOTAI_CLOUD_SERVICE_CODEC_H264,
    XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG,
    XIAOTAI_CLOUD_SERVICE_CODEC_H264_THEN_MJPEG,
    XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG_THEN_H264,
    XIAOTAI_CLOUD_SERVICE_CODEC_H265 = 7
} xiaotai_cloud_service_codec;

/* Unordered video capabilities share the existing one-byte codec fields.
 * The tag distinguishes sets from legacy codes. Never discard unknown bits
 * from a received set or interpret the tag as a wire codec. */
#define XIAOTAI_CLOUD_SERVICE_VIDEO_SET_TAG 0x80U
#define XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_H264 (1U << 0)
#define XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_MJPEG (1U << 1)
#define XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_H265 (1U << 2)
#define XIAOTAI_CLOUD_SERVICE_VIDEO_BITS_ALL \
    (XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_H264 | XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_MJPEG | \
     XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_H265)
#define XIAOTAI_CLOUD_SERVICE_VIDEO_SET(bits) ((uint8_t)(XIAOTAI_CLOUD_SERVICE_VIDEO_SET_TAG | (bits)))

#ifdef __cplusplus
constexpr
#endif
static inline uint8_t xiaotai_cloud_service_video_bits(uint8_t codec)
{
    if (codec & XIAOTAI_CLOUD_SERVICE_VIDEO_SET_TAG) {
        const unsigned bits = codec & ~XIAOTAI_CLOUD_SERVICE_VIDEO_SET_TAG;
        return (bits & ~XIAOTAI_CLOUD_SERVICE_VIDEO_BITS_ALL) ? 0 : (uint8_t)bits;
    }
    switch (codec) {
    case XIAOTAI_CLOUD_SERVICE_CODEC_H264: return XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_H264;
    case XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG: return XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_MJPEG;
    case XIAOTAI_CLOUD_SERVICE_CODEC_H265: return XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_H265;
    case XIAOTAI_CLOUD_SERVICE_CODEC_H264_THEN_MJPEG:
    case XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG_THEN_H264:
        return XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_H264 | XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_MJPEG;
    default: return 0;
    }
}

/* op 省略场景时保留原值，清空发送空对象，替换完整提交该场景。
 * 非替换时方向全零。替换时至少一项非零，各方向取上述编码，UNKNOWN
 * 省略字段（未知），NONE 明确撤回。音频仅支持 PCMA，视频单编码可取
 * H265、H264 或 MJPEG。stream/call 发数组（撤回为空数组），保留既有
 * 有序组合的顺序。VIDEO_SET 仅用于 stream/call 视频方向，按固定优先级
 * h265 > h264 > mjpeg 序列化。voip 仅发单编码字符串或 "none"。
 * 空集合 0x80、含未知位的集合、音频或 voip 使用 VIDEO_SET 等非法组合
 * 均返回 INVALID_ARG。 */
typedef struct {
    uint8_t op, up_audio, down_audio, up_video, down_video;
} xiaotai_cloud_service_profile_scene;

typedef enum {
    XIAOTAI_CLOUD_SERVICE_VIDEO_RES_MODE_NONE = 0,   /* 省略 video_res_mode */
    XIAOTAI_CLOUD_SERVICE_VIDEO_RES_MODE_FIT_SCREEN, /* "fit_screen" */
    XIAOTAI_CLOUD_SERVICE_VIDEO_RES_MODE_FILL_SCREEN /* "fill_screen" */
} xiaotai_cloud_service_video_res_mode;

/* 仅当场景为 REPLACE、up_video 指定有效上行视频编码且 has_video_layout
 * 为真时上报数值型 aspect_ratio、camera_rotation 与默认值为 "contain" 的
 * object_fit，否则省略这些字段。宽高为旋转前的实际采集像素数。
 * camera_rotation_deg 为 90 或 270 时按 up_height / up_width 计算，
 * 为 0 或 180 时按 up_width / up_height 计算，其他值或未声明按 0 度处理。
 * 任一维度为 0 时按 4:3 回退，90/270 度取 0.75，0/180 度取 1.3333333333。
 *
 * 以下面向微信 VoIP / 通话下行视频的可选扩展字段全部零值默认省略，
 * 保持既有零初始化调用方向后兼容（JSON 键名与 profiles.voip 约定一致）：
 * - has_down_video_rotation 为真（且场景为 REPLACE、down_video 为有效编码）
 *   时上报整数 down_video_rotation（0/90/180/270 度，其他值按 0 度处理）；
 * - has_mirror 为真（且场景为 REPLACE、任一视频方向有效）时同时上报布尔
 *   hor_mirror 与 vert_mirror；
 * - video_res_mode 非 NONE（且场景为 REPLACE、down_video 为有效编码）时上报
 *   video_res_mode（"fit_screen" / "fill_screen"），非法枚举返回 INVALID_ARG。 */
typedef struct {
    uint16_t up_width, up_height, camera_rotation_deg;
    bool has_video_layout;
    uint16_t down_video_rotation_deg;
    bool has_down_video_rotation;
    bool has_mirror;
    bool hor_mirror;
    bool vert_mirror;
    xiaotai_cloud_service_video_res_mode video_res_mode;
} xiaotai_cloud_service_video_layout;

typedef struct {
    char version[24], chip[48], board[48], hw_rev[48], family[48];
    xiaotai_cloud_service_profile_scene stream, call, voip;
    xiaotai_cloud_service_video_layout stream_layout, call_layout, voip_layout;
    /* 供 voip 等场景替换时上报的屏幕逻辑像素数，任一为 0 视为无屏，省略两项。 */
    uint16_t screen_width;
    uint16_t screen_height;
    /* 正整数显式指定构建号，0 沿用从 version 推导构建号的规则。 */
    uint32_t build_number;
} xiaotai_cloud_service_profile_fields;
typedef struct { char id[64], code[8]; int64_t version; bool assigned; } xiaotai_cloud_service_room;
typedef struct { xiaotai_cloud_service_room room; char session_id[33]; } xiaotai_cloud_service_link;
typedef enum { XIAOTAI_CLOUD_SERVICE_JOINED,
    XIAOTAI_CLOUD_SERVICE_LEFT } xiaotai_cloud_service_state;
typedef enum { XIAOTAI_CLOUD_SERVICE_NOT_SENT,
    XIAOTAI_CLOUD_SERVICE_UNKNOWN,
    XIAOTAI_CLOUD_SERVICE_BROKER_CONFIRMED } xiaotai_cloud_service_delivery;
typedef enum {
    XIAOTAI_CLOUD_SERVICE_BIND_REASON_NONE,
    XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH,
    XIAOTAI_CLOUD_SERVICE_BIND_MALFORMED_GRANT,
    XIAOTAI_CLOUD_SERVICE_BIND_SUBSCRIPTION_REJECTED
} xiaotai_cloud_service_bind_reason;
typedef enum { XIAOTAI_CLOUD_SERVICE_SAVE_PENDING,
    XIAOTAI_CLOUD_SERVICE_SAVED } xiaotai_cloud_service_save_state;
typedef struct {
    bool known;
    uint32_t remaining_ms;
    int64_t expires_at_unix_s; /* 服务端下发的绑定码 exp 到期 Unix 时间戳（秒）；0 表示未知 */
    uint32_t remaining_s;      /* 绑定码剩余整秒数（服务端 exp 与本地预算取较小值）；known=false 时为 0 */
} xiaotai_cloud_service_expiry;

/* 会话操作由可阻塞工作线程按意图串行调用，禁止在回调或 ISR 调用。
 * 并行例外为稳定登录代的 call_reject、绑定等待期的 bind_fetch_tts 和业务
 * owner 在锁外调用的非阻塞裁决 try_commit_voip_camera，见各自约定。
 * 调用方在外层协调指针借用与最终释放。
 * 字符串容量含 NUL，逐字段有界校验，超长 INVALID_SIZE，格式错误 INVALID_ARG，不截断。
 * 除明确借用的许可字外，输入借用至返回，异步任务不得借用调用栈。
 * 输出归调用方，出错清空本次可写业务数据，
 * reason、delivery 按下文处理。创建复制配置，失败 *out = NULL。销毁时擦除私有令牌、
 * 授权及缓冲，临时副本及时擦除。身份用毕调用 identity_clear。
 *
 * 启动配置优先使用 override_base（最多 246 字节，内部追加 /services），否则用完整
 * builtin_url。HTTP 未传超时使用 http_ms，0 表示 15000 ms。显式 timeout_ms、
 * bind_budget_ms (B) 和 cleanup_margin_ms (Mgn) 均须为正，后两者不代表云端有效期。 */
xiaotai_err_t xiaotai_cloud_service_session_create(
    const xiaotai_cloud_service_session_options *options,
    xiaotai_cloud_service_session **out);

/* HTTP 撤销判定：④a 仅在当前身份签名的 POST /v1/device/token 或持有效正式令牌的请求
 * （含 /v1/device/profile）收到完整、无重定向的 HTTP 410 且业务码为整数 6006
 * 时确认远端解绑。两项缺一不可。正式令牌业务调用（含内部换票）统一返回
 * XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND。仅直接调用下列两个登录入口时沿用 NOT_FOUND
 * 表示同一撤销结果。其他接口的 NOT_FOUND 只表示资源缺失，绝不能据此清理账号。
 *
 * 业务 HTTP 401 可能是 JWT 过期或时钟偏差，④a 必须先用长期签名身份调用
 * POST /v1/device/token 换票。成功（HTTP 200、业务码 200 且令牌有效）则更新令牌
 * 并保持在线，不盲重放有副作用的请求。换票成功本身不代表原业务请求成功。
 * 换票本身的 401 不递归刷新。401、403、5xx、断网、超时、单次 MQTT 断连和
 * 联系人刷新均不构成撤销。②只消费语义结果，不解析状态码、报文或私有事件。 */
#define XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND 0x7301

/* 登录必有完整身份，设备号、密钥、指纹有效长度上限分别为 64、256、17 字节。
 * 签名由云服务先检查 xiaotai_clock_synced，未同步返回 INVALID_STATE，Unix 毫秒整除
 * 1000 取秒，经系统接口取两次随机数生成 nonce。业务不提供时钟或随机数，不持有令牌。
 * 首次登录成功后才开放在线及认证业务。 */
xiaotai_err_t xiaotai_cloud_service_session_login(
    xiaotai_cloud_service_session *s,
    const xiaotai_cloud_service_login_fields *in,
    uint32_t timeout_ms);

/* 由可阻塞工作线程串行调用，沿用 session_login 的准入、超时和返回码。
 * 防重号标识 client_id 为 NULL 或空串时等价于 session_login；否则须以 NUL 结尾，
 * 不含终止符最多 64 字节，超长返回 XIAOTAI_ERR_INVALID_SIZE，不截断。
 * 输入仅借至返回。成功时按登录代复制标识，失败不改变已有登录代。置换和销毁时
 * 擦除旧副本，重登未提供标识或传空串时不得沿用上代标识。
 * 标识仅传给 RTC 启动，不用于 MQTT、临时绑定或登录指纹，也不得从三者推导或复用。 */
xiaotai_err_t xiaotai_cloud_service_session_login_with_client_id(
    xiaotai_cloud_service_session *s,
    const xiaotai_cloud_service_login_fields *login,
    const char *client_id,
    uint32_t timeout_ms);

/* login、online_stop、bind_close、destroy 与拒接同锁准入。拒接在先，重登及普通关闭
 * 返回 BUSY，不换凭据。切换在先，拒绝新请求。destroy 先封门，在途调用或清理未排空
 * 返回 BUSY 并保留指针，仅允许排空和继续销毁。关闭幂等，清理未完 BUSY，销毁成功
 * 清零并置空。 */
xiaotai_err_t xiaotai_cloud_service_session_destroy(
    xiaotai_cloud_service_session **s);

/* 云服务按在线代次独占一个调度器，常驻心跳 30 秒，15 秒仅供测试。定时只投递，
 * 工作任务按在线态调用内部 presence_heartbeat，presence 只唤醒和发布，不另起定时器。
 * 断线暂停，重连重置，停止撤销并丢弃旧代 tick。协议 keepalive 独立。 */
xiaotai_err_t xiaotai_cloud_service_online_start(
    xiaotai_cloud_service_session *s,
    uint32_t timeout_ms);
xiaotai_err_t xiaotai_cloud_service_online_stop(
    xiaotai_cloud_service_session *s);

/* 首次绑定顺序为 report、code、open、receive、read_identity、本人确认和外部可靠保存、
 * confirm、close。Report 的 identity 为 NULL 时首次无签名，否则必须完整。临时客户端
 * 标识不得写入身份。成功原子替换 code[17]、temp_token[1024]、temp_client_id[65]。
 * 首次真实成功启动单调预算 B，覆盖展示、连接、订阅、授权等待、本人确认、保存和回执。
 * 每步取调用截止、总截止和可信服务截止（若有）的最早者。活动连接中不刷新。
 *
 * HTTP 200 且业务码 40901 返回 BUSY，业务随即读 code。仅同会话、环境、指纹、身份
 * 上下文一致且未过本地截止、未消费、未关闭时原样保留完整三元组，允许 code 和 open，
 * 不重置预算。无缓存、跨会话、上下文不同、重启或失效时两者均 INVALID_STATE，等待新
 * Report。不得从错误响应恢复或混配新旧字段。普通 bind_report 即使携带完整身份
 * 签名也不允许轮换身份或接受 KEEP。 */
xiaotai_err_t xiaotai_cloud_service_bind_report(
    xiaotai_cloud_service_session *s,
    const xiaotai_cloud_service_report_fields *in,
    uint32_t timeout_ms);

/* 仅在收到上述明确撤销结果或核验通过的 XIAOTAI_EVENT_CLOUD_SERVICE_UNBIND 后，
 * ②串行核实来源环境、指纹、旧身份和独立身份代次仍匹配，丢弃迟到结果。
 * 同一绑定的重复、跨通道及并发撤销只触发一次重绑。停止登录重试，保留旧身份，
 * 关闭正式会话后显式调用本入口签名取码。首次联网登录和仅 MQTT 重连均须复核绑定。
 * in->identity 必须是完整旧身份，identity_generation 是该身份的非零代次快照，
 * 不得用登录、连接或授权代次代替；缺身份或零代次返回 INVALID_ARG，不降级为首次。
 * 签名、预算、错误和后续步骤沿用普通 Report，读取改用 rebind_read_identity。
 * 40901 复用还须模式及身份代次一致。活动会话或待存期间重入返回 BUSY，不换基准、
 * 不接管已有会话；仅原调用方可继续使用匹配缓存。跨模式须先显式 close。
 *
 * 业务串行裁决取消、保存准入和回执准入，每步核对逻辑会话和当前身份代次。
 * 取消、总截止或无关身份变更立即封闭后续步骤并 bind_close；迟到结果不得作用于
 * 新会话。同一保存操作成功引起的代次变化仅由持有该引用的业务更新后续核对基准。
 * 在途保存按 identity.h 收尾，不撤销已提交的前滚决定，不因迟到成功补发回执。 */
xiaotai_err_t xiaotai_cloud_service_rebind_report(
    xiaotai_cloud_service_session *s,
    const xiaotai_cloud_service_report_fields *in,
    uint32_t identity_generation,
    uint32_t timeout_ms);

/* 成功给出真实验证码与有效期限。若服务端 Report 响应下发了可信绑定码 exp，
 * 置 known=true，expires_at_unix_s 为服务端到期 Unix 时间戳（秒，仅相对时长时为 0），
 * remaining_ms 与 remaining_s 取服务端剩余期限和本地预算较小值；未下发或不可信时
 * expiry 全零（known=false）。同码复用（含 40901 幂等返回）不得重置倒计时。
 * 未报告、过期、关闭返回 INVALID_STATE，容量不足 INVALID_SIZE，失败清空可写码
 * 和 expiry。验证码和凭据不进日志。 */
xiaotai_err_t xiaotai_cloud_service_bind_code(
    xiaotai_cloud_service_session *s,
    char *code,
    size_t cap,
    xiaotai_cloud_service_expiry *expiry);

#define XIAOTAI_CLOUD_SERVICE_BIND_TTS_CODE_DIGITS 6u
#define XIAOTAI_CLOUD_SERVICE_BIND_TTS_SAMPLE_RATE_HZ 8000u
#define XIAOTAI_CLOUD_SERVICE_BIND_TTS_CHANNELS 1u
#define XIAOTAI_CLOUD_SERVICE_BIND_TTS_BITS_PER_SAMPLE 16u
#define XIAOTAI_CLOUD_SERVICE_BIND_TTS_SAMPLE_BYTES 2u
#define XIAOTAI_CLOUD_SERVICE_BIND_TTS_MAX_BYTES (320u * 1024u)

/** 调用方独占的原始 PCM 缓冲，容量和有效长度均以字节计。 */
typedef struct xiaotai_cloud_service_bind_pcm {
    uint8_t *data;   /**< 调用方提供的堆或池内存，禁止在任务栈分配大缓冲。 */
    size_t capacity; /**< 输入容量。 */
    size_t size;     /**< 输出长度，仅成功时非零。 */
} xiaotai_cloud_service_bind_pcm;

/** 首次绑定或重绑在 bind_open 成功后按需拉取一次本代绑定码语音。
 * 仅限独立工作线程，阻塞网络 I/O，禁止在 owner、回调或 ISR 调用。
 * ④a 短锁核对并快照本代临时凭证，不回退到登录凭证，不持锁联网。
 * 可与绑定接收、授权处理、确认和关闭并行，不阻塞这些步骤，不改变绑定状态。
 * 同一会话仅一项下载在途，重复准入返回 BUSY。调用方投递及消费时核对绑定代次。
 * 取消绑定用 bind_close，关闭或接受有效授权立即废止下载并请求中止，不等待下载。
 * 发送前及提交结果时复核代次与截止，取消或失代返回 INVALID_STATE，迟到不交付。
 * 调用方保持会话及缓冲有效至返回，排空前不得释放。凭证、码和音频均不得记录。
 *
 * @param s 当前绑定等待会话。无有效临时凭证、非等待态或码与本代不符返回 INVALID_STATE。
 * @param code 恰好六位 ASCII 数字后接 NUL，保留前导零。长度或格式错误均返回 INVALID_ARG。
 * @param timeout_ms 正数，沿用绑定最早截止，超时中止并返回 TIMEOUT，不延长绑定预算。
 * @param out 借用至返回，与输入不重叠。空指针（含 data）、零容量或零超时返回 INVALID_ARG。
 * @return OK 给出 8 kHz 单声道 16-bit 原始 PCM。空音频、长度非 2 字节整数倍或
 * 响应类型错误返回 INVALID_RESPONSE。超过容量或 MAX_BYTES 返回 INVALID_SIZE，不截断。
 * 分配失败 NO_MEM，其他传输失败 FAIL。失败时可写的 size 置零并安全擦除本次写入；
 * ④a 返回前擦除私有副本，调用方用毕或丢弃结果时安全清零缓冲并释放。
 */
xiaotai_err_t xiaotai_cloud_service_bind_fetch_tts(
    xiaotai_cloud_service_session *s,
    const char *code,
    uint32_t timeout_ms,
    xiaotai_cloud_service_bind_pcm *out);

/* open、receive、confirm、retry 必填 reason，入口置 XIAOTAI_CLOUD_SERVICE_BIND_REASON_NONE。
 * 拒订置 XIAOTAI_CLOUD_SERVICE_BIND_SUBSCRIPTION_REJECTED，授权帧或字段畸形置 XIAOTAI_CLOUD_SERVICE_BIND_MALFORMED_GRANT，
 * 身份冲突置 XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH，均返回 INVALID_RESPONSE。原因不携带凭据或差异
 * 位置。调用之间发现冲突立即封闭发布入口并锁存，下次带 reason 的绑定操作优先返回
 * 冲突，显式 close 清除。仅由受影响操作返回原因，回调不得直接通知业务。
 *
 * 首次和补发的临时客户端均禁用自动重连。仅禁用模式返回 NOT_SUPPORTED 时允许回退，
 * 其他错误原样返回。回退显式设 reconnect_ms >= B + Mgn，宽整数计算，超过 INT_MAX
 * 拒绝启动。0 会取默认 3000 ms。延长间隔不能阻止 stop 无限阻塞期间重连和重投。
 * 使用同一发现环境的 mqtt、真实 Report 的 temp_client_id 同作客户端标识和用户名，
 * 密码为 temp_token。仅订阅 device/{temp_client_id}/cmd QoS1，无 sn_ 前缀、notify、
 * up 或业务心跳。只接受同实例同代正包号匹配的 SUBACK，恰好一项且授权 QoS1。
 * 拒绝降级至 0、拒订及畸形响应，错号忽略，确认前帧隔离。
 *
 * owner 回调只做有界复制、入口排序和非阻塞投递，记录不可变实例上下文、代次、操作号、
 * 入口序号和单调时刻。启动提交前 wake 返回 INVALID_STATE，仅由调用方等待超时判定
 * 截止。提交后定时路径通过 xiaotai_mqtt_wake 请求唤醒，owner 同序标记截止、断线与
 * 确认，串行工作任务消费并执行阻塞调用。回调禁止联网、写存储和业务判断。包号返回前
 * 的早到事件缓存后匹配，同刻按入口序，截止及以后迟到，错号不续期。提交后唤醒失败、
 * 丢事件或无法判序不得报成功。调用方到期原子封闭结果，owner 恢复不得补报。 */
xiaotai_err_t xiaotai_cloud_service_bind_open(
    xiaotai_cloud_service_session *s,
    uint32_t timeout_ms,
    xiaotai_cloud_service_bind_reason *reason);

/* 工作任务按精确主题、总长、偏移和末片组帧，拒 retained、超长、缺片、重复关键字段
 * 及嵌入零。校验真实顶层 type 再解析，忽略无关类型。首次仅接受 auth_grant 的 IDENTITY
 * 双字段，拒绝 KEEP 和残缺授权，零回执。所有模式均拒绝残缺授权。
 * 引用不含凭据，不可序列化、持久化或跨会话。首次交付一次，绑定逻辑会话及授权代次，
 * 连接代次仅限定当次收发，重连重验复用逻辑引用。
 *
 * 普通绑定按 MAC 固定身份。合法授权与同环境已存、待存或引用已交付身份比较，
 * 首帧交付即为可信基准，即使尚未开始保存。先验证边界、非空，拒嵌入零，以显式长度和
 * 零填充固定 65、257 字节数组规范化，常量时间比较长度与全部固定字节，两字段始终比较
 * 再合并差异，不短路、不用 strcmp 或提前退出的 memcmp，不裁剪或转换大小写。除业务
 * 必要保存副本外不外传、不上总线、不记录，所有出口安全擦除副本。
 * 两项完全相同即同授权，同代重发合并，不重复交付、写入或触发确认。任一不同为身份
 * 冲突，不能算畸形。立即禁止本代发布，隔离清理连接。业务拒绝并保留原身份和待存记录，
 * 不覆盖、不自动重绑，不为冲突授权发成功或失败回执。
 *
 * 唯一例外：显式 rebind_report 会话的首个合法授权可以不同于签名旧身份。
 * KEEP 始终按签名旧身份解析，IDENTITY 取完整双字段。首个有效结果即锁定本代
 * 唯一比较基准，后续含重连重验仍按上述合并和冲突规则处理；已选新身份后收到
 * KEEP 或旧身份也是冲突。不得以新帧改选候选。 */
xiaotai_err_t xiaotai_cloud_service_bind_receive(
    xiaotai_cloud_service_session *s,
    uint32_t timeout_ms,
    xiaotai_cloud_service_grant_ref *out,
    xiaotai_cloud_service_bind_reason *reason);
xiaotai_err_t xiaotai_cloud_service_bind_read_identity(
    xiaotai_cloud_service_session *s,
    xiaotai_cloud_service_grant_ref ref,
    xiaotai_cloud_service_identity *out);

/* 两个读取入口不可跨模式。重绑读取须在保存前传入业务当前身份代次，与 Report
 * 快照及引用所属会话匹配；错代、错模式或引用失效返回 INVALID_STATE。输出均必填，
 * 缺失返回 INVALID_ARG，失败清空可写 out 并置 replace=false。成功给出有效身份：
 * KEEP 或双字段与旧身份完全相同，replace=false，本人确认后沿用可靠旧记录，
 * 不写存储、不换代，按 SAVED 处理；不同则 replace=true，仅为待存候选。
 * 本人确认后由业务按 identity.h 可靠保存（STRINGS 前滚完成，RECORD 原子提交），
 * 成功后才替换运行身份并 confirm。仅暂存成功不算保存成功；失败不回执、不另选，
 * 关闭后按持久化契约恢复。两条成功路径均沿用下述回执和重试规则。 */
xiaotai_err_t xiaotai_cloud_service_rebind_read_identity(
    xiaotai_cloud_service_session *s,
    xiaotai_cloud_service_grant_ref ref,
    uint32_t identity_generation,
    xiaotai_cloud_service_identity *out,
    bool *replace);
void xiaotai_cloud_service_identity_clear(
    xiaotai_cloud_service_identity *identity);

/* 仅在本人确认和身份可靠保存后调用。保存失败不调用。每代最多提交一次
 * {"ack":true} 至 device/{temp_client_id}/ack，QoS1 SEND_NOW。首次及补发均依赖
 * 云端书面确认按设备幂等，须覆盖自动重投、跨连接补发及并发。无需先查询。
 * confirm 和 retry 必填 out，初始 XIAOTAI_CLOUD_SERVICE_NOT_SENT，仅记录本次送达，返回码表示调用结果。
 * 发布前退出（含 BUSY、冲突、无效引用）均未发送，无效引用 INVALID_STATE，不泄露
 * 其他会话状态。已提交后发现冲突停止继续发送，保留真实送达事实。
 *
 * SEND_NOW 观测                                    返回码         本次 out
 * 准入 INVALID_ARG                                  INVALID_ARG    XIAOTAI_CLOUD_SERVICE_NOT_SENT
 * NO_MEM（host 满箱或分配失败、平台预检或原生 -2）   NO_MEM         XIAOTAI_CLOUD_SERVICE_NOT_SENT
 * 准入 INVALID_STATE 已观察断线                      FAIL           XIAOTAI_CLOUD_SERVICE_NOT_SENT
 * 平台原生 -1（含分配失败）、写失败或可能已发        FAIL           XIAOTAI_CLOUD_SERVICE_UNKNOWN
 * 断线竞态无先行匹配确认或匹配确认前断线             FAIL           XIAOTAI_CLOUD_SERVICE_UNKNOWN
 * 接纳后截止无匹配确认                               TIMEOUT        XIAOTAI_CLOUD_SERVICE_UNKNOWN
 * 截止前唯一匹配确认先到                             OK             XIAOTAI_CLOUD_SERVICE_BROKER_CONFIRMED
 *
 * 前三项由端口保证未入队。接纳成功不等于送达。仅同实例、有效连接代次、唯一待决操作、
 * 正包号匹配的 PUBLISHED 先于断线并严格早于截止才锁定代理确认，随后断线不改终态。
 * 断线先到则终止本代，已发布的未决结果锁定未知，不回滚已存身份。自动重连不得复活
 * 旧代，旧回调不得读取新代，跨代同号无效。业务按授权保留历史，后次未发送不抹去
 * 既往未知，直到匹配确认或权威核对。核对不补造 PUBACK，代理确认或登录不证明最终绑定。 */
xiaotai_err_t xiaotai_cloud_service_bind_confirm(
    xiaotai_cloud_service_session *s,
    xiaotai_cloud_service_grant_ref ref,
    uint32_t timeout_ms,
    xiaotai_cloud_service_delivery *out,
    xiaotai_cloud_service_bind_reason *reason);

/* 已确认的有效引用直接返回 INVALID_STATE + XIAOTAI_CLOUD_SERVICE_NOT_SENT，无新连接或发布，原确认不变。
 * 可重试引用的 expected 借自原待存或可靠记录，须与引用基准及新帧均相符。有效 expected
 * 不同返回 INVALID_RESPONSE + XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH + XIAOTAI_CLOUD_SERVICE_NOT_SENT，不算 INVALID_ARG。
 * 旧代未静默、stop 失败或状态未知、清理占槽时 BUSY，不新建连接。静默后在剩余预算内
 * 使用同一 Report 凭据创建新实例，重新仅订阅 cmd，等 SUBACK 并重验授权。凭据失效、
 * 连接拒绝或未获有效授权不盲发、不自动换绑、不续期。仅业务显式重试，不循环。
 * XIAOTAI_CLOUD_SERVICE_SAVED 表示本人已确认且可靠保存，匹配后内部执行本代 confirm，只补回执，不重复绑定
 * 或保存。XIAOTAI_CLOUD_SERVICE_SAVE_PENDING 匹配后合并原操作，OK + XIAOTAI_CLOUD_SERVICE_NOT_SENT，保留同一引用，不调用
 * confirm、不发布。原操作可靠保存成功后业务才首次 confirm，等待中重入 retry 为 BUSY，
 * 写失败仅关闭。跨掉电由业务依据可靠记录恢复。 */
xiaotai_err_t xiaotai_cloud_service_bind_retry(
    xiaotai_cloud_service_session *s,
    xiaotai_cloud_service_grant_ref ref,
    const xiaotai_cloud_service_identity *expected,
    xiaotai_cloud_service_save_state saved,
    uint32_t timeout_ms,
    xiaotai_cloud_service_delivery *out,
    xiaotai_cloud_service_bind_reason *reason);

/* 自动停连保留逻辑引用与比较基准，显式关闭废止引用和缓存。断线、超时、关闭先废止
 * 操作和旧代，闸门只丢弃，专用清理任务异步 stop，禁止 owner 或回调 stop。启动前预留
 * 有限进程槽，每逻辑会话最多一个待清理临时实例，满则 BUSY。阻塞中不重复 stop、不释放槽。
 * stop 失败后状态未定，按未静默隔离。保留实例、上下文、闸门、引用计数、借用缓冲和槽，
 * 回调只丢弃并释放本次引用。前次 stop 已返回且满足端口重试条件才可重试。仅 stop 成功、
 * 回调静默、在途调用和队列引用归零后 destroy，成功后擦除释放一次。无法安全销毁持续
 * 隔离并脱敏报告故障，永久占槽由产品提示重启，不强拆、不自动重启、不以超时判清理完成。 */
xiaotai_err_t xiaotai_cloud_service_bind_close(
    xiaotai_cloud_service_session *s);

/* 版本沿用 major.minor.patch、-dev、-rc.N 及构建号推导规则。校验 UTF-8，chip、board
 * 必填，hw_rev、family 可空。配置提供字段，云服务编码。正式令牌续期及
 * XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND 见登录契约。 */
xiaotai_err_t xiaotai_cloud_service_profile(
    xiaotai_cloud_service_session *s,
    const xiaotai_cloud_service_profile_fields *fields);

/* 房间号最多 63 字节，设备 peer 最多 64 字节。加入用 6 位数字码，密码 4 位数字。
 * session_id 为 32 个十六进制字符。未分配返回 OK 且 assigned=false。
 * 访问引用绑定逻辑会话和访问代次，不含凭据，不可序列化或跨会话。描述符和令牌由
 * 云服务保管，成功置换、退出、重登、销毁后旧引用失效，在途引用排空才擦除。
 * 房间 heartbeat_s 为 1 至 300，异常回落 30，通话为 0。业务仅报告 joined/left 变化，
 * 云服务按房间间隔续报，left 或 leave 撤销。 */
xiaotai_err_t xiaotai_cloud_service_room_join(
    xiaotai_cloud_service_session *s,
    const char *code,
    const char *password);
xiaotai_err_t xiaotai_cloud_service_room_assignment(
    xiaotai_cloud_service_session *s,
    xiaotai_cloud_service_room *out);
xiaotai_err_t xiaotai_cloud_service_room_create(
    xiaotai_cloud_service_session *s,
    const char *password);
xiaotai_err_t xiaotai_cloud_service_room_connect(
    xiaotai_cloud_service_session *s,
    const xiaotai_cloud_service_link *link,
    xiaotai_cloud_service_access *out);
xiaotai_err_t xiaotai_cloud_service_room_presence(
    xiaotai_cloud_service_session *s,
    const xiaotai_cloud_service_link *link,
    xiaotai_cloud_service_state state);
xiaotai_err_t xiaotai_cloud_service_room_leave(
    xiaotai_cloud_service_session *s,
    const xiaotai_cloud_service_room *room);
xiaotai_err_t xiaotai_cloud_service_call_info(
    xiaotai_cloud_service_session *s,
    const char *peer,
    const char *room,
    xiaotai_cloud_service_access *out);
/* video 表示本次外呼意图。④a 保持原意图，显式语音不开视频。显式视频无匹配方向时，
 * ④a 向 ② 返回明确错误，由 ② 按产品策略决定是否另发纯语音请求。 */
xiaotai_err_t xiaotai_cloud_service_call_request(
    xiaotai_cloud_service_session *s,
    const char *peer,
    bool video,
    char *room,
    size_t cap);

/* 唯一允许并行的拒接操作。短锁核验登录、代次、无切换或关闭及唯一拒接槽，复制 room，
 * 固定本代凭据快照引用。每次独占 HTTP 实例、请求、响应、解析和结果内存，无共享静态
 * 缓冲，锁外 I/O，退出擦除并减引用。第二个拒接或切换中 BUSY，未登录或已关闭 INVALID_STATE。 */
xiaotai_err_t xiaotai_cloud_service_call_reject(
    xiaotai_cloud_service_session *s,
    const char *room);
xiaotai_err_t xiaotai_cloud_service_call_cancel(
    xiaotai_cloud_service_session *s,
    const char *room);
xiaotai_err_t xiaotai_cloud_service_call_hangup(
    xiaotai_cloud_service_session *s,
    const char *room);

/* 以下操作沿用会话准入和所有权规则。登录后由可阻塞工作线程串行调用，
 * 除下述一次性裁决外，仅允许已有的独立拒接并行。输入默认借至返回，输出为调用方持有的值，失败清零
 * 有效范围内的可写输出。空指针、非法枚举或零代次 INVALID_ARG，容量越界
 * INVALID_SIZE，未登录、阶段不符或引用失效 INVALID_STATE，冲突或排空中 BUSY，
 * 云端响应无效 INVALID_RESPONSE，超过会话请求时限 TIMEOUT，分配失败 NO_MEM，
 * 其他传输失败 FAIL。异步失败使用相同错误码，不透出后端错误或凭据。 */
typedef enum {
    XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE,
    XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT
} xiaotai_cloud_service_contact_source;

/* 对端视角的已上报视频编码，可取 xiaotai_cloud_service_codec 视频值
 * 或 VIDEO_SET。用 xiaotai_cloud_service_video_bits() 解析各方向的能力，
 * 本端上行与对端下行、本端下行与对端上行分别求交集。UNKNOWN（零）、
 * NONE 和非法值均不提供该方向能力。联系人按刷新代使用，信令按本次呼叫使用。 */
typedef struct xiaotai_cloud_service_peer_video {
    uint8_t up_video, down_video;
} xiaotai_cloud_service_peer_video;

typedef struct {
    xiaotai_cloud_service_contact_source source;
    char id[65], name[65], number[21];
    bool online_known, online;
    xiaotai_cloud_service_peer_video peer_video;
} xiaotai_cloud_service_contact;
typedef struct {
    char wx_app_id[65], wx_model_id[65], wx_user_openid[65], name[65];
} xiaotai_cloud_service_voip_contact;
/* 微信联系人不透明路由引用：绑定会话、登录代与当前通讯录刷新代次，不含任何 wx_*
 * 私有凭据，不可序列化、持久化或跨会话复用。仅 ④a 内部据此解析路由凭据。 */
typedef struct { uint64_t opaque[2]; } xiaotai_cloud_service_wechat_ref;
/* 只读微信联系人展示条目：供 ② 投影多微信联系人列表与选人拨号，严禁包含 wx_* 凭据。 */
typedef struct {
    xiaotai_cloud_service_wechat_ref ref;
    char name[65];
    bool video_capable;
    xiaotai_cloud_service_peer_video peer_video; /* video_capable 不能单独授权视频 */
    /* xiaotai_cloud_service_codec，本机上行和下行，零为 UNKNOWN。
     * 只供当前在线代、通讯录路由和已发布桥接档案下发起视频邀请。
     * 与 peer_video 互斥，不能代替本次接听信令。 */
    uint8_t bridge_up, bridge_down;
} xiaotai_cloud_service_wechat_entry;
typedef struct {
    size_t count, skipped, dropped;
    size_t devices, wechat;
    /* 独立保留平台首位微信联系人，即使列表溢出也不换人。
     * 缺失时全零。路由标识仅用于呼叫，不交给界面或日志。 */
    bool has_first_wechat;
    xiaotai_cloud_service_voip_contact first_wechat;
} xiaotai_cloud_service_contact_stats;

/* 每次刷新一次。items、out_stats 必填，cap 为 1..256 个元素，越界时不访问数组。
 * 按平台顺序保留前 cap 个有效项；count 为写入数，其余槽清零。无效项、未知来源、
 * 与已写入项同来源同 ID 的重复项计 skipped。满后继续检查，有效但放不下计 dropped。
 * devices、wechat 分别统计有效项（含 dropped）。部分装满、溢出或空列表均 OK，
 * 列表缺失或类型错误 INVALID_RESPONSE，整次失败不交付部分结果。
 * 字符串均以 NUL 结尾。ID 为 1..64 字节 UTF-8，不截断。号码可缺省为空串，
 * 提供时为可选前导 + 和至少一位数字，共最多 20 字节。名称依次取备注、名称、
 * 设备名中首个非空且不超过 256 字节的 UTF-8 文本，均无则为空，展示时只保留
 * 完整字符组成的最长 64 字节以内前缀。仅设备明确返回布尔值时 online_known
 * 为真，否则 online_known 和 online 均为假。 */
xiaotai_err_t xiaotai_cloud_service_contacts(
    xiaotai_cloud_service_session *s,
    xiaotai_cloud_service_contact *items,
    size_t cap,
    xiaotai_cloud_service_contact_stats *out_stats);

/* 每轮 AI 启动前申请一次，heartbeat_s 为 0。与 room_connect、call_info 共用
 * 同一访问槽和失效规则，成功才置换。端点、对端描述符和临时凭据均留在④a。 */
xiaotai_err_t xiaotai_cloud_service_ai_access(
    xiaotai_cloud_service_session *s,
    xiaotai_cloud_service_access *out_access);

typedef enum {
    XIAOTAI_CLOUD_SERVICE_RTC_IDLE,
    XIAOTAI_CLOUD_SERVICE_RTC_LISTEN,
    XIAOTAI_CLOUD_SERVICE_RTC_DIAL
} xiaotai_cloud_service_rtc_mode;
typedef enum {
    XIAOTAI_CLOUD_SERVICE_RTC_READY,
    XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED,
    XIAOTAI_CLOUD_SERVICE_RTC_ENDED,
    XIAOTAI_CLOUD_SERVICE_RTC_CLOSED
} xiaotai_cloud_service_rtc_state;
#define XIAOTAI_EVENT_CLOUD_SERVICE_RTC "cloud.service.rtc"
typedef struct {
    uint64_t generation;
    xiaotai_cloud_service_rtc_state state;
    xiaotai_err_t result;
} xiaotai_cloud_service_rtc_event;

/* ENDED 的可选详情，原 RTC 事件的长度与投递规则保持不变。
 * ④a 在同代 ENDED 前最多投递一次详情，event 是对应 ENDED 的副本。
 * 订阅方只缓存当前代原因，仍按原 ENDED 收尾，不等待详情，也不重复收尾。
 * 缺失详情、未知值均按 UNKNOWN 处理。详情投递失败不得阻止原事件。 */
#define XIAOTAI_EVENT_CLOUD_SERVICE_RTC_ENDED_DETAIL "cloud.service.rtc.ended_detail"
typedef enum {
    XIAOTAI_CLOUD_SERVICE_RTC_END_UNKNOWN = 0,
    XIAOTAI_CLOUD_SERVICE_RTC_END_LOCAL,
    XIAOTAI_CLOUD_SERVICE_RTC_END_REMOTE,
    XIAOTAI_CLOUD_SERVICE_RTC_END_REFUSED,
    XIAOTAI_CLOUD_SERVICE_RTC_END_TIMEOUT,
    XIAOTAI_CLOUD_SERVICE_RTC_END_FAILED
} xiaotai_cloud_service_rtc_end_reason;
typedef struct {
    xiaotai_cloud_service_rtc_event event;
    xiaotai_cloud_service_rtc_end_reason reason;
} xiaotai_cloud_service_rtc_ended_event;

/* ②仲裁后每轮选择一个模式，generation 由调用方为本进程所有会话分配，
 * 非零、递增且不复用。④a独占后端、登录身份副本和单路连接，负责轮询和释放。
 * LISTEN 仅监听对端拨入（如呼出后等待接听、被查看），无需访问引用。
 * DIAL 仅启动，收到 READY 后由同一工作线程调用一次 rtc_connect。
 * 非 IDLE 启动要求无活动代；同代重复启动 BUSY，复用已结束代 INVALID_STATE。
 * 启动和连接的 OK 只表示接纳。后端回调只投递，④a按代串行向事件总线复制
 * 上述事件至 data，size 为结构体大小，消费方在回调内复制并按代过滤。
 * 正常顺序 READY、CONNECTED、ENDED、CLOSED；失败或取消可跳过未达到的阶段。
 * ENDED 表示连接结束或启动/连接失败，result 为 OK 或对应错误，其他阶段为 OK。
 * 旧代回调不得作用于新代。事件入队失败时进入排空，调用方可用 IDLE 核实收尾。
 *
 * IDLE 首次接纳后若尚未排空也返回 BUSY，OK 只表示已排空。
 * IDLE 指定当前代取消监听或连接、断开并停止后端，不停止在线保活；自然结束也
 * 走相同排空。撤销本代使用的引用，待回调和在途访问释放后擦除凭据副本，
 * 仅排空后发一次 CLOSED。排空期间重复 IDLE 返回 BUSY，最近已收尾代重复
 * IDLE 返回 OK，不匹配的代次 INVALID_STATE，禁止误关新代。新启动在旧代未
 * 排空时 BUSY。重登须先结束 RTC；online_stop 只停止在线服务，不代替 IDLE。
 * session_destroy 封门后自行驱动排空，BUSY 时仅重试销毁，不依赖事件被消费。 */
xiaotai_err_t xiaotai_cloud_service_rtc_start(
    xiaotai_cloud_service_session *s,
    xiaotai_cloud_service_rtc_mode mode,
    uint64_t generation);

/* 同一会话、当前登录代和访问代才可接纳。call_info 连接设备，ai_access 和
 * room_connect 连接服务，由④a按来源选择。非 DIAL、未就绪、代次不符或
 * 已连接返回 INVALID_STATE，在途重复请求 BUSY。接纳时固定凭据直至排空，置换或
 * 退出使旧引用立即不可再用，不影响已固定的在途访问。 */
xiaotai_err_t xiaotai_cloud_service_rtc_connect(
    xiaotai_cloud_service_session *s,
    uint64_t generation,
    xiaotai_cloud_service_access_ref ref);

typedef struct {
    bool connected;
    uint32_t online, offline, heartbeats, heartbeats_skipped, publish_failures;
} xiaotai_cloud_service_online_stats;

/* 每次诊断采样一次。仅在 online_start 成功至停止前读取同一在线代的一致快照，
 * 断线期间仍可读，停止后 INVALID_STATE。依次为当前连接态、上线、下线、
 * 客户端接纳的心跳、离线时跳过的心跳、发布失败次数；计数从零开始，按
 * 2^32 回绕，重连延续，新在线代重置。只读，不触发 I/O、续报或重置定时器。 */
xiaotai_err_t xiaotai_cloud_service_online_snapshot(
    xiaotai_cloud_service_session *s,
    xiaotai_cloud_service_online_stats *out_snapshot);

/* 在 rtc_connect 接纳前由串行工作线程只读复制 ai_access 返回的角色标识，
 * 不发起 I/O，不消费引用。仅接受本会话当前登录代、当前访问代的 AI 引用；
 * 其他来源、跨会话、重登、访问槽置换、退出或连接接纳后均为 INVALID_STATE。
 * 仅返回非敏感 role_id，不返回凭据、令牌、端点或用户标识。副本归调用方，
 * 引用失效不影响已取得的副本。角色缺省或为空时成功写入空串。
 * cap 为字节数，含结尾 NUL（最多需 65 字节）。容量不足（含零）返回
 * INVALID_SIZE，不截断。空指针 INVALID_ARG，准入冲突 BUSY，失败时清零可写输出。 */
xiaotai_err_t xiaotai_cloud_service_ai_role_id(
    xiaotai_cloud_service_session *s,
    xiaotai_cloud_service_access_ref ref,
    char *out_role_id,
    size_t cap);

/* 来电信令与 RTC 连接是两条独立的事件流。下列事件通过框架队列按来源顺序
 * 复制整个值到 data，size 为对应结构大小。订阅者在回调中复制，交工作线程
 * 按代过滤，不在回调中调用会话操作。事件不含会话指针或传输句柄。 */
#define XIAOTAI_EVENT_CLOUD_SERVICE_CALL_SIGNAL "cloud.service.call_signal"
typedef enum {
    XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
    XIAOTAI_CLOUD_SERVICE_CALLEE_ANSWERED,
    XIAOTAI_CLOUD_SERVICE_CALL_CANCEL,
    XIAOTAI_CLOUD_SERVICE_CALL_REJECT,
    XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL
} xiaotai_cloud_service_signal_kind;

typedef struct {
    uint64_t online_generation;
    xiaotai_cloud_service_signal_kind kind;
    char room_id[64];
    char caller_id[65];
    bool video; /* 来电请求视频，缺省为语音 */
    xiaotai_cloud_service_peer_video peer_video;
    uint8_t video_dir; /* xiaotai_cloud_service_voip_direction，本端视角 */
} xiaotai_cloud_service_call_signal;

#define XIAOTAI_EVENT_CLOUD_SERVICE_VOIP_SIGNAL "cloud.service.voip_signal"
typedef enum {
    XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING = 1,
    XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED,
    XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED,
    XIAOTAI_CLOUD_SERVICE_VOIP_REJECTED,
    XIAOTAI_CLOUD_SERVICE_VOIP_ENDED
} xiaotai_cloud_service_voip_kind;
/* 设备与微信来电、呼出回推均用本端视角。④a 如实上报双方能力与请求方向。
 * 仅 video 为真且 video_dir 为以下三种视频方向之一时才可按匹配能力启用
 * 相应方向。零或越界值不授权视频，旧 video 为真但方向未定时保留未定状态。
 * 能力不匹配时，是否降级为语音由 ② 按产品策略决定。 */
typedef enum {
    XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO = 0,
    XIAOTAI_CLOUD_SERVICE_VOIP_SENDONLY,
    XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV,
    XIAOTAI_CLOUD_SERVICE_VOIP_RECVONLY = 3
} xiaotai_cloud_service_voip_direction;
typedef enum {
    XIAOTAI_CLOUD_SERVICE_VOIP_DECLINED = 1,
    XIAOTAI_CLOUD_SERVICE_VOIP_BUSY
} xiaotai_cloud_service_voip_reason;

typedef struct { uint64_t opaque[2]; } xiaotai_cloud_service_voip_ref;
typedef struct {
    uint64_t online_gen, attempt; /* 来电 attempt 为零，呼出回传原值 */
    xiaotai_cloud_service_voip_ref ref;
    uint8_t kind; /* xiaotai_cloud_service_voip_kind */
    bool video;
    char name[65];
    xiaotai_cloud_service_peer_video peer_video;
    /* 微信仅显式视频类型可请求视频。语音、缺失或未知类型一律
     * video=false、video_dir=AUDIO，不因联系人具备视频能力而开启视频。 */
    uint8_t video_dir; /* xiaotai_cloud_service_voip_direction */
    /* xiaotai_cloud_service_codec，本机上行和下行，零为 UNKNOWN。
     * 本次网关桥接只在显式视频房间缺少整个对端
     * 报价时有效。与 peer_video 互斥，仍受 video_dir 和本地能力限制。
     * 同一在线代次撤回或更换档案后，旧邀请不可再申请接入。 */
    uint8_t bridge_up, bridge_down;
} xiaotai_cloud_service_voip_signal;

/* 微信信令单独投递，不重复发设备来电。凭据仅存④a，不交给①②。
 * 工作线程串行调用，沿用 contacts 准入与错误码。每次呼出使用本在线代
 * 唯一非零 attempt，dir 为主叫视频方向，reason 为拒接原因。取消只匹配
 * 本次呼出。引用绑定会话、在线代和呼叫，结束即失效，禁止持久化。
 * access 沿用单访问槽，仅交付不透明引用和零心跳，供 rtc_connect 连接服务。 */
/* 读取本会话最近一次成功 contacts 刷新缓存的第 index 位微信联系人（按平台顺序，
 * 从 0 开始，不发起网络 I/O）。④a 在内部私有缓存中保管对应 wx_* 路由凭据，
 * 本接口仅返回展示名、视频能力与不透明 ref。
 * 空指针 INVALID_ARG，未登录或尚未成功刷新通讯录 INVALID_STATE，index 越界
 * NOT_FOUND，竞争或排空中 BUSY；失败时清零 *out。 */
xiaotai_err_t xiaotai_cloud_service_wechat_contact_get(
    xiaotai_cloud_service_session *s,
    uint16_t index,
    xiaotai_cloud_service_wechat_entry *out);

/* 按不透明微信联系人引用发起微信呼叫，沿用 voip_call 的线程模型、准入、attempt
 * 唯一性与错误码。④a 按 ref 校验会话、登录代与通讯录代次并在内部取用私有 wx_*
 * 凭据，绝不向 ①② 外泄任何 wx_* 字段。
 * 空会话、零 attempt、非法 dir 或全零 ref 返回 INVALID_ARG；未在线、attempt 重复、
 * 跨会话或通讯录已刷新的过期 ref 返回 INVALID_STATE；无 voip 服务 NOT_FOUND；
 * 竞争或排空中 BUSY。 */
xiaotai_err_t xiaotai_cloud_service_voip_call_by_ref(
    xiaotai_cloud_service_session *s,
    xiaotai_cloud_service_wechat_ref ref,
    uint8_t dir,
    uint64_t attempt);

xiaotai_err_t xiaotai_cloud_service_voip_call(
    xiaotai_cloud_service_session *s, const xiaotai_cloud_service_voip_contact *contact,
    uint8_t dir, uint64_t attempt);
xiaotai_err_t xiaotai_cloud_service_voip_access(
    xiaotai_cloud_service_session *s, xiaotai_cloud_service_voip_ref ref,
    xiaotai_cloud_service_access *out);
xiaotai_err_t xiaotai_cloud_service_voip_reject(
    xiaotai_cloud_service_session *s, xiaotai_cloud_service_voip_ref ref, uint8_t reason);
xiaotai_err_t xiaotai_cloud_service_voip_cancel(
    xiaotai_cloud_service_session *s, uint64_t attempt);

/* VoIP 视频上行的一次性启动裁决。④a 在撤销同步域内只核验邀请、档案和连接，
 * 产品准入由 ② 决定。业务 owner 持会话引用并核对期限，在业务锁外、媒体 start 前调用。
 * 不等待、不自旋、不分配、不联网、不回调、不改访问槽，返回前解除保护。
 * permit 指向本代独占的自然对齐 32 位许可字，已绑定媒体。空或错位 INVALID_ARG，
 * 不支持有界原子操作 NOT_SUPPORTED。仅 OK 原子地从待定 0 置为开放 1 并借至
 * 本代 RTC CLOSED 且在途访问排空。撤销原子置为终态 2，禁止新交付。
 * 失败不借用、不改写，非待定 INVALID_STATE。全部访问须顺序一致原子化。
 * 空会话、邀请任一分量为零或零 RTC 代返回 INVALID_ARG。以 RTC 连接固定的
 * 会话、在线代、邀请和 RTC 代核对上行报价与档案。失效、未连接、排空、
 * 无上行或已消费返回 INVALID_STATE。竞争立即 BUSY，未消费且不得启动。
 * 与撤销在同一同步域决定先后，OK 仅一次，启动失败也不返还。先撤销则
 * 不得成功；成功后撤销也须立即封闭该代送帧并可靠触发终止和清理。
 * 不保证硬件已执行启动时仍有效。详见 docs/development/voip-camera-contract.md。 */
xiaotai_err_t xiaotai_cloud_service_try_commit_voip_camera(
    xiaotai_cloud_service_session *s,
    xiaotai_cloud_service_voip_ref invitation, uint64_t rtc_generation, uint32_t *permit);

/** 云端联系人变更范围。范围仅作提示，未知值按 ALL 处理。 */
typedef enum {
    XIAOTAI_CLOUD_SERVICE_CONTACTS_ALL = 0, /**< 全部或来源未指定。 */
    XIAOTAI_CLOUD_SERVICE_CONTACTS_WECHAT = 1, /**< 微信联系人。 */
    XIAOTAI_CLOUD_SERVICE_CONTACTS_DEVICE = 2 /**< 设备联系人。 */
} xiaotai_cloud_service_contacts_scope;

/** 云端联系人变更提示。事件总线按值复制，data 仅在回调期间有效。 */
typedef struct {
    uint64_t online_generation; /**< 收到变更时的非零在线代，停止后失效。 */
    xiaotai_cloud_service_contacts_scope scope; /**< 本次变更可能影响的范围。 */
} xiaotai_cloud_service_contacts_updated;

/**
 * @brief 云端通讯录有变更，本地快照可能已过期。
 *
 * 载荷为 xiaotai_cloud_service_contacts_updated。订阅者在回调内校验载荷长度和
 * 当前在线代，忽略离线或旧代通知，只唤醒工作线程异步刷新完整通讯录。
 * 通知可重复，刷新期间收到的变更合并为一次后续刷新。
 * 本地联系人及拨号引用以刷新成功后的结果为准。
 */
#define XIAOTAI_EVENT_CLOUD_SERVICE_CONTACTS_UPDATED "cloud.service.contacts_updated"

/* 正式连接的只读标识。在线代沿用 online_generation，自动重连不变。
 * 每次成功连接（含重连）分配本在线代内不复用的非零连接代，断线立即失效。
 * 两者均非零才有效，不得以可回绕的在线统计计数或身份代次替代。 */
typedef struct {
    uint64_t online_generation;
    uint64_t connection_generation;
} xiaotai_cloud_service_connection;

/* 串行工作线程读取当前连接的一致快照，无 I/O。空指针 INVALID_ARG，
 * 未连接或已停止 INVALID_STATE，竞争 BUSY，失败清零可写输出。 */
xiaotai_err_t xiaotai_cloud_service_connection_snapshot(
    xiaotai_cloud_service_session *s,
    xiaotai_cloud_service_connection *out);

/* ④a 将正式连接 device/sn_{device_id}/cmd 与 device/sn_{device_id}/notify 上
 * 完整、非保留、顶层 type 唯一且为 "unbind" 的消息统一投递到本主题。
 * 首片固定来源，拒绝跨连接组帧及旧代回调。同一连接重复通知合并，队列满时
 * 保留待投递状态，仅在本连接仍有效时重试。data 按值复制完整的
 * xiaotai_cloud_service_connection，不携带原文或凭据。
 * ②不订阅 presence.signal。回调只校验载荷长度、复制并唤醒串行工作线程，
 * 后者与 connection_snapshot 核对两代，离线、零代、错代均丢弃，BUSY 稍后重验。
 * 匹配即按 rebind_report 契约撤销，无需等待下一次登录。 */
#define XIAOTAI_EVENT_CLOUD_SERVICE_UNBIND "cloud.service.unbind"

#define XIAOTAI_EVENT_CLOUD_SERVICE_ROOM_SIGNAL "cloud.service.room_signal"
typedef enum {
    XIAOTAI_CLOUD_SERVICE_ROOM_ASSIGNMENT_CHANGED = 1,
    XIAOTAI_CLOUD_SERVICE_ROOM_CLOSED
} xiaotai_cloud_service_room_signal_kind;
typedef struct {
    uint64_t online_generation;
    int64_t assignment_version;
    uint8_t kind; /* room_assignment_changed 唤醒同步，room_closed 按房间关闭 */
    char room_id[64]; /* 关系变化可空，关闭必填 */
} xiaotai_cloud_service_room_signal;

/* 每次 online_start 成功后读取一次本进程唯一、非零且不复用的在线代。
 * 断线重连不换代。停止后旧代事件失效，再次启动须重新读取。沿用 online_snapshot
 * 的准入，未启动或已停止 INVALID_STATE，空指针 INVALID_ARG，失败时输出清零。
 * ④a 在接收时固定来源代。仅在本代在线服务有效时，按枚举顺序将 call_incoming、
 * callee_answered、call_cancel、call_reject、room_cancel 分别映射为上列类型。
 * 每条合法信令投递一次，不透传原始报文。房间必填，来电主叫必填，其余允许为空。
 * 过滤顶层或载荷中标记的微信通道及微信通话，丢弃未知类型、
 * 畸形或超长字段，不截断。入队失败计入丢弃，不伪造取消或自动拒接。
 * ②按在线代、房间与业务状态处理重发及已接听通知，拒接仍走独立 call_reject。 */
xiaotai_err_t xiaotai_cloud_service_online_generation(
    xiaotai_cloud_service_session *s,
    uint64_t *out_generation);

#define XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX 2048U
#define XIAOTAI_EVENT_CLOUD_SERVICE_RTC_COMMAND "cloud.service.rtc.command"
#define XIAOTAI_EVENT_CLOUD_SERVICE_RTC_KEY "cloud.service.rtc.key"

typedef struct {
    uint64_t generation;
    uint32_t word;
    uint16_t size;
    uint8_t data[XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX];
} xiaotai_cloud_service_rtc_command_event;

typedef struct {
    uint64_t generation;
    uint8_t stream;
} xiaotai_cloud_service_rtc_key_event;

/* COMMAND 保留对端完整命令字和前 size 字节，余下清零。不假设文本或终止符。
 * KEY 表示对端请求本地指定视频流的关键帧。两者仅交付给当前 RTC 代，
 * 在 CONNECTED 之后、ENDED 之前投递。连接成功同批收到的通知须按此序缓存交付。
 * 丢弃旧连接的回调。④a 收到当前连接的非法长度、暂存溢出或事件入队失败时，
 * 以 FAIL 结束该代并排空，不阻塞回调。已入队的迟到事件仍须由订阅者按代过滤。
 *
 * 以下订阅、关键帧与命令操作由可阻塞工作线程串行调用，按需逐次提交给④a的 RTC 所有者执行。
 * 要求该会话本代已 CONNECTED。空会话、零代次或非零长度却无数据 INVALID_ARG，
 * 非当前代、未连接或已结束 INVALID_STATE，切换、排空或队列满 BUSY，不等空位。
 * 输入借至返回，排队前复制。断开或销毁时停止接纳，取消未执行项并返回
 * INVALID_STATE，已执行中的操作与其副本均排空后才允许 CLOSED 或销毁成功。
 * OK 表示后端接受，不能推断对端已收到。等待上限为会话 http_ms，超时 TIMEOUT，
 * 尚未执行的项撤销，已提交的结果未知，不自动重发。分配失败 NO_MEM，
 * 缺后端能力 NOT_SUPPORTED，其他传输错误 FAIL。 */
xiaotai_err_t xiaotai_cloud_service_rtc_subscribe_audio(
    xiaotai_cloud_service_session *s,
    uint64_t generation,
    uint8_t stream,
    bool on);

xiaotai_err_t xiaotai_cloud_service_rtc_subscribe_video(
    xiaotai_cloud_service_session *s, uint64_t generation, uint8_t stream, bool on);

/* 房间连接沿用上述串行提交与错误码。④a 封装 0x2200，连接就绪后
 * 10 秒内首发带 id 的 join_room，初始关麦。加入后按变化同步 speaking/off，
 * 退出发送无 id 的 leave_room，不更改平台分配。 */
xiaotai_err_t xiaotai_cloud_service_room_rtc_join(
    xiaotai_cloud_service_session *s, uint64_t generation);
xiaotai_err_t xiaotai_cloud_service_room_rtc_mic(
    xiaotai_cloud_service_session *s, uint64_t generation, bool speaking);
xiaotai_err_t xiaotai_cloud_service_room_rtc_leave(
    xiaotai_cloud_service_session *s, uint64_t generation);

typedef struct {
    uint64_t revision;
    uint16_t count;
    char name[65];
    bool speaking; /* 多人可同时为真 */
} xiaotai_cloud_service_room_member;

/* 工作线程只读本代成员快照，无 I/O。revision 为零取当前非零修订号，
 * 后续按同一修订号从索引 0 枚举，成员或发言变化递增。空指针或零代次
 * INVALID_ARG，旧代或旧版本 INVALID_STATE，越界 NOT_FOUND，竞争 BUSY。 */
xiaotai_err_t xiaotai_cloud_service_room_member_read(
    xiaotai_cloud_service_session *s, uint64_t generation, uint64_t revision,
    uint16_t index, xiaotai_cloud_service_room_member *out);

/* 请求对端在指定视频流发送关键帧。 */
xiaotai_err_t xiaotai_cloud_service_rtc_request_key(
    xiaotai_cloud_service_session *s,
    uint64_t generation,
    uint8_t stream);

/* 逐字节发送，不改写命令字。size 为 0 时允许 data 为 NULL，
 * 超过 XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX 返回 INVALID_SIZE，不分片。 */
xiaotai_err_t xiaotai_cloud_service_rtc_send_command(
    xiaotai_cloud_service_session *s,
    uint64_t generation,
    uint32_t word,
    const uint8_t *data,
    size_t size);

/** 请求结果分类。仅描述本次操作，重试次数与退避由业务决定。 */
typedef enum {
    XIAOTAI_CLOUD_SERVICE_REQUEST_UNKNOWN = 0, /**< 信息不足，禁止据此自动重试。 */
    XIAOTAI_CLOUD_SERVICE_REQUEST_OK,          /**< 本次请求成功，异步任务可能仍在执行。 */
    XIAOTAI_CLOUD_SERVICE_REQUEST_RETRYABLE,   /**< 暂时失败，可重试尚未提交的操作。 */
    XIAOTAI_CLOUD_SERVICE_REQUEST_PERMANENT,   /**< 当前条件下不可重试。 */
    XIAOTAI_CLOUD_SERVICE_REQUEST_NOT_FOUND,   /**< 查询的资源不存在，不能推断提交失败。 */
    XIAOTAI_CLOUD_SERVICE_REQUEST_UNCONFIRMED  /**< 可能已提交，须按原业务标识查询后再决定。 */
} xiaotai_cloud_service_request_result;

/** 对端匹配快照，调用方按值持有，仅对本次通讯录快照有效。 */
typedef struct {
    bool matches;  /**< 非空目标与该对端的服务侧标识相符，不含展示名匹配。 */
    bool routable; /**< 旧式呼叫所需路由完整，与目标是否匹配无关。 */
} xiaotai_cloud_service_peer_match;

/** 检查旧通讯录首位对端。新通讯录仍按联系人 ID 匹配并用不透明引用拨号。
 * 任意线程可调用，无 I/O，不保留指针。peer 为空或无效时返回全零。
 * @param peer 借用至返回的首位联系人快照，不得跨刷新复用。
 * @param target 借用至返回的 NUL 结尾目标标识，空指针或空串只检查路由。
 * @return 不含路由凭据的匹配结果，重名消歧由调用方负责。
 */
xiaotai_cloud_service_peer_match xiaotai_cloud_service_match_peer(
    const xiaotai_cloud_service_voip_contact *peer, const char *target);

/** 来电拒接决定。调用方持有，不携带鉴权材料。 */
typedef struct {
    xiaotai_cloud_service_voip_ref invitation; /**< 本会话在线代的来电引用，结束即失效。 */
    xiaotai_cloud_service_voip_reason reason;  /**< 用户拒接 DECLINED 或占线 BUSY。 */
} xiaotai_cloud_service_reject_request;

/** 在工作线程串行通知云服务拒接，服务负责鉴权与请求构造，无需建立媒体连接。
 * @param s 已登录会话，调用期间由调用方维持有效。
 * @param request 输入只借至返回。旧 voip_reject 入口保留一个过渡版本。
 * @return XIAOTAI_OK 已通知。空指针、全零引用或非法原因 INVALID_ARG，引用仅一项为零、
 * 已失效或指向呼出时 INVALID_STATE。仅 BUSY 保留有效来电供重试。受理后即使服务
 * 缺失 NOT_FOUND、能力缺失 NOT_SUPPORTED、分配失败 NO_MEM、超时 TIMEOUT、
 * 响应无效 INVALID_RESPONSE 或传输失败 FAIL，也终结本地邀请。
 */
xiaotai_err_t xiaotai_cloud_service_reject_invitation(
    xiaotai_cloud_service_session *s, const xiaotai_cloud_service_reject_request *request);

/** RTC 业务动作。序号分配、媒体能力声明和编码由云服务负责。 */
typedef enum {
    XIAOTAI_CLOUD_SERVICE_RTC_ACTION_NONE = 0,    /**< 未指定，禁止发送。 */
    XIAOTAI_CLOUD_SERVICE_RTC_CONFIRM_CALL,       /**< 被叫确认设备通话。 */
    XIAOTAI_CLOUD_SERVICE_RTC_PULL_VIDEO,         /**< 请求对端下发通话视频。 */
    XIAOTAI_CLOUD_SERVICE_RTC_JOIN_ROOM,          /**< 加入本代绑定房间，初始关麦。 */
    XIAOTAI_CLOUD_SERVICE_RTC_SET_MIC,            /**< 更新房间发言状态。 */
    XIAOTAI_CLOUD_SERVICE_RTC_LEAVE_ROOM          /**< 退出实时房间，保留分配关系。 */
} xiaotai_cloud_service_rtc_action;

/** 调用方按值构造，未使用字段清零。 */
typedef struct {
    uint64_t generation;                     /**< 已连接的非零 RTC 代次。 */
    xiaotai_cloud_service_rtc_action action;  /**< 本次发送的业务动作。 */
    uint32_t request_id;                     /**< 入会和发言动作的本代唯一非零关联号，其他为零。 */
    char room_id[64];                        /**< 仅确认设备通话必填，非空且以 NUL 结尾。 */
    bool speaking;                           /**< 仅 SET_MIC 使用，真为发言，假为关麦。 */
} xiaotai_cloud_service_rtc_request;

/** RTC 领域通知类型。 */
typedef enum {
    XIAOTAI_CLOUD_SERVICE_RTC_SIGNAL_NONE = 0,  /**< 未初始化，不投递。 */
    XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED,   /**< 本代对端已确认通话。 */
    XIAOTAI_CLOUD_SERVICE_RTC_JOIN_RESULT,      /**< 入会响应，已检查会话及双向音频能力。 */
    XIAOTAI_CLOUD_SERVICE_RTC_MIC_RESULT,       /**< 服务返回的发言状态响应，可缺省。 */
    XIAOTAI_CLOUD_SERVICE_RTC_MEMBERS_CHANGED   /**< 成员快照更新，可按本代重读。 */
} xiaotai_cloud_service_rtc_signal_kind;

/** 事件总线主题，载荷为 xiaotai_cloud_service_rtc_signal，与旧 COMMAND 主题独立。 */
#define XIAOTAI_EVENT_CLOUD_SERVICE_RTC_SIGNAL "cloud.service.rtc.signal"

/** 仅在 CONNECTED 与 ENDED 之间按接收顺序发布。回调内借用，可整值复制。
 * 消费者过滤迟到代次和过期关联号。云服务丢弃无法关联的响应，校验回显房间
 * 与本代绑定一致，允许旧服务省略回显。成员变化后以 room_member_read 读取快照。
 */
typedef struct {
    uint64_t generation;                        /**< 来源 RTC 代次，非零。 */
    xiaotai_cloud_service_rtc_signal_kind kind; /**< 本次通知类型。 */
    uint32_t request_id;                        /**< 入会或发言响应回传业务关联号，通知为零。 */
    xiaotai_err_t result;                       /**< OK 成功，拒绝、房间不符或能力不兼容为 INVALID_RESPONSE。 */
    char room_id[64];                           /**< 设备通话确认的非空房间号，以 NUL 结尾，其余为空串。 */
} xiaotai_cloud_service_rtc_signal;

/** 工作线程串行发送，沿用 rtc_send_command 的队列、超时、排空与错误约定。
 * 旧命令入口和事件保留一个过渡版本，同一业务只消费一种事件。
 * @param s 调用期间保持有效的会话。
 * @param request 只借至返回，入队前复制。入会与发言关联号由服务映射，禁止直接编码。
 * 仅已受理的请求消耗本代非零 request_id，竞争返回 BUSY 时可原样重试。
 * @return XIAOTAI_OK 仅表示后端接受。room_id 在数组容量内无 NUL 终止符返回 INVALID_SIZE。
 * 空指针、零代次、非法动作、重复使用已受理的非零 request_id 或其他字段错误返回 INVALID_ARG。
 * 过期、未连接、连接类型与动作不匹配或房间阶段不符（未入会发送 SET_MIC 或 LEAVE_ROOM，
 * 已入会再次发送 JOIN_ROOM）返回 INVALID_STATE。超时 TIMEOUT（交付未知），分配失败
 * NO_MEM，能力缺失 NOT_SUPPORTED，其他发送失败 FAIL。
 */
xiaotai_err_t xiaotai_cloud_service_rtc_send(
    xiaotai_cloud_service_session *s, const xiaotai_cloud_service_rtc_request *request);

/** 关麦、松键或离房的输入控制线程串行调用，非 ISR，禁止从帧或后端回调调用。
 * generation 与上行帧入口相同，进程内单调且不可复用。允许已绑定、尚未连接的
 * 活动代次预先暂停，连接后仍暂停。成功关闭音频入队，丢弃尚未提交的队列和
 * 已取帧，作废正在复制的音频，写出本代唯一非零 ticket。暂停期间有效音频入队
 * 或复制被作废返回 XIAOTAI_FRAME_AGAIN，丢弃该帧，禁止重试；未连接或关闭后
 * 入口返回 XIAOTAI_FRAME_INACTIVE。已入队的 OK 不保证交付。视频不受影响。
 * 提交点为发送线程调用后端前的最后一次受锁检查，至多一帧已提交音频可在
 * 返回后完成。不等待网络。IDLE、自然结束、销毁封门或进入排空立即废止票据，
 * 关闭先行时两接口均拒绝操作，不重开入口。失败不改变持有者或输出参数。
 * @return 零代次或空指针 INVALID_ARG，未绑定、过期或关闭 INVALID_STATE，
 * 仍有持有者 BUSY，成功 OK。
 */
xiaotai_err_t xiaotai_cloud_service_rtc_hold_audio(uint64_t generation, uint64_t *ticket);

/** 同一控制线程仅在媒体切换成功且旧借用全部排空后调用。媒体失败或借用未排空
 * 时必须保持暂停，直至安全完成切换或本代终止。仅匹配本代持有者的票据可用一次，
 * 不重放旧帧。关闭优先，失败不改变持有者。线程限制同 hold_audio。
 * @return 零参数 INVALID_ARG，过期、关闭、未暂停或票据不匹配 INVALID_STATE，
 * 尚在复制 BUSY，成功 OK。
 */
xiaotai_err_t xiaotai_cloud_service_rtc_resume_audio(uint64_t generation, uint64_t ticket);

/* 本地回环诊断。demo_code 仅为固定演示值 482913，未取得时为 0，
 * 不可用于绑定。bind_reports 为上报尝试次数。requests 包含注入故障的
 * 回环请求，refused 仅计回环端校验不通过的请求。 */
typedef struct {
    uint32_t demo_code;
    uint8_t bind_reports;
    bool granted, logged_in, profiled;
    uint16_t contacts, devices, wechat;
    uint8_t faults_safe, faults_total;
    uint32_t requests, refused;
} xiaotai_cloud_service_selftest_result;

/* 可阻塞工作线程按需串行调用，禁止在回调或 ISR 调用。同步执行一轮，
 * 不联网、不发事件、不要求登录、不读写真实身份，不修改会话运行态（含令牌、
 * 发现缓存、绑定、在线、RTC 与定时器）。④a 使用独立模拟数据，返回前擦除并
 * 释放私有工作区。输入借至返回，out 归调用方，输入输出不得重叠。
 *
 * s 与 options 至多传一项：两者均 NULL 使用内置样例地址；仅 s 非 NULL 时
 * 只读复用该不透明会话内已发现或已配置的地址（已完成发现时校验并使用其
 * device 与 call 地址；若该会话曾尝试发现并失败，不得静默回退到启动配置或
 * 样例地址；尚未尝试发现时按该会话启动配置校验并推导回环基址，不触发网络
 * 发现）；仅 options 非 NULL 时离线校验其启动配置地址（沿用 session_create
 * 的 override_base 优先且不静默回退 builtin_url 与 HTTP 准入规则，忽略
 * http_ms、bind_budget_ms 与 cleanup_margin_ms）。
 *
 * 首次上报模拟超时，第二次取得演示码，忽略畸形授权后接受有效授权，再登录、
 * 校验并提交档案、读取联系人（设备和微信各 2 个）。登录和联系人各注入
 * 401、404、500、超时、非法 JSON、截断、超长和业务错误 8 种故障。
 * faults_total 计实际注入次数，faults_safe 计按预期拒绝且原结果未变的次数。
 *
 * 全部通过且 16 次故障均安全拒绝、refused 为 0 返回 OK。任一诊断未通过
 * （含配置或发现的 device/call 地址缺失、非法或发现已失败，或档案内容不合法）
 * 返回 FAIL，保留本轮阶段和计数供定位，未完成项为零：device 或启动配置地址
 * 无效时在绑定阶段即失败（demo_code 为 0，granted、logged_in、profiled 均为
 * false，contacts 为 0）；device 有效而 call 缺失或非法时在联系人阶段失败
 * （contacts 为 0）；档案内容按 profile 接口规则在档案阶段校验。
 *
 * 准入与参数错误均清零可写输出：profile 或 out 为空、或 s 与 options 同时
 * 非空返回 INVALID_ARG；profile 或 options 任一字符串字段容量内无 NUL 返回
 * INVALID_SIZE；s 正在关闭或排空返回 INVALID_STATE；s 正处于独占切换返回
 * BUSY；工作区分配失败返回 NO_MEM。 */
xiaotai_err_t xiaotai_cloud_service_selftest(
    const xiaotai_cloud_service_session *s,
    const xiaotai_cloud_service_session_options *options,
    const xiaotai_cloud_service_profile_fields *profile,
    xiaotai_cloud_service_selftest_result *out);

#ifdef __cplusplus
}
#endif
