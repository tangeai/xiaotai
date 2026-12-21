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
typedef struct {
    char override_base[247], builtin_url[256];
    uint32_t http_ms, bind_budget_ms, cleanup_margin_ms;
} xiaotai_cloud_service_session_options;
typedef struct { xiaotai_cloud_service_identity identity; char fingerprint[18]; } xiaotai_cloud_service_login_fields;
typedef struct { char fingerprint[18]; const xiaotai_cloud_service_identity *identity; } xiaotai_cloud_service_report_fields;
typedef struct { uint64_t opaque[2]; } xiaotai_cloud_service_grant_ref;
typedef struct { uint64_t opaque[2]; } xiaotai_cloud_service_access_ref;
typedef struct { xiaotai_cloud_service_access_ref ref; uint32_t heartbeat_s; } xiaotai_cloud_service_access;
typedef struct { char version[24], chip[48], board[48], hw_rev[48], family[48]; } xiaotai_cloud_service_profile_fields;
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
typedef struct { bool known; uint32_t remaining_ms; } xiaotai_cloud_service_expiry;

/* 会话操作由可阻塞工作线程按意图串行调用，禁止在回调或 ISR 调用。
 * 仅 call_reject 可与稳定登录代的普通业务并行。调用方在外层串行化指针借用与最终释放。
 * 字符串容量含 NUL，逐字段有界校验，超长 INVALID_SIZE，格式错误 INVALID_ARG，不截断。
 * 输入借用至返回，异步任务不得借用调用栈。输出归调用方，出错清空本次可写业务数据，
 * reason、delivery 按下文处理。创建复制配置，失败 *out = NULL。销毁时擦除私有令牌、
 * 授权及缓冲，临时副本及时擦除。身份用毕调用 identity_clear。
 *
 * 启动配置优先使用 override_base（最多 246 字节，内部追加 /services），否则用完整
 * builtin_url。HTTP 未传超时使用 http_ms，0 表示 15000 ms。显式 timeout_ms、
 * bind_budget_ms (B) 和 cleanup_margin_ms (Mgn) 均须为正，后两者不代表云端有效期。 */
xiaotai_err_t xiaotai_cloud_service_session_create(
    const xiaotai_cloud_service_session_options *options,
    xiaotai_cloud_service_session **out);

/* 登录必有完整身份，设备号、密钥、指纹有效长度上限分别为 64、256、17 字节。
 * 签名由云服务先检查 xiaotai_clock_synced，未同步返回 INVALID_STATE，Unix 毫秒整除
 * 1000 取秒，经系统接口取两次随机数生成 nonce。业务不提供时钟或随机数，不持有令牌。
 * 首次登录成功后才开放在线及认证业务。 */
xiaotai_err_t xiaotai_cloud_service_session_login(
    xiaotai_cloud_service_session *s,
    const xiaotai_cloud_service_login_fields *in,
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
 * Report。不得从错误响应恢复或混配新旧字段。 */
xiaotai_err_t xiaotai_cloud_service_bind_report(
    xiaotai_cloud_service_session *s,
    const xiaotai_cloud_service_report_fields *in,
    uint32_t timeout_ms);

/* 成功给出真实验证码，当前 expiry = {false, 0} 表示未知。将来有可信期限才置 known，
 * 剩余毫秒取服务和本地预算较小值。未报告、过期、关闭返回 INVALID_STATE，容量不足
 * INVALID_SIZE，失败清空可写码和 expiry。验证码和凭据不进日志。 */
xiaotai_err_t xiaotai_cloud_service_bind_code(
    xiaotai_cloud_service_session *s,
    char *code,
    size_t cap,
    xiaotai_cloud_service_expiry *expiry);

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
 * 双字段，拒绝 KEEP 和残缺授权，零回执。已有身份重绑的 KEEP 另行定义。
 * 引用不含凭据，不可序列化、持久化或跨会话。首次交付一次，绑定逻辑会话及授权代次，
 * 连接代次仅限定当次收发，重连重验复用逻辑引用。
 *
 * 同设备上报 MAC 决定固定身份。合法授权与同环境已存、待存或引用已交付身份比较，
 * 首帧交付即为可信基准，即使尚未开始保存。先验证边界、非空，拒嵌入零，以显式长度和
 * 零填充固定 65、257 字节数组规范化，常量时间比较长度与全部固定字节，两字段始终比较
 * 再合并差异，不短路、不用 strcmp 或提前退出的 memcmp，不裁剪或转换大小写。除业务
 * 必要保存副本外不外传、不上总线、不记录，所有出口安全擦除副本。
 * 两项完全相同即同授权，同代重发合并，不重复交付、写入或触发确认。任一不同为身份
 * 冲突，不能算畸形。立即禁止本代发布，隔离清理连接。业务拒绝并保留原身份和待存记录，
 * 不覆盖、不自动重绑，不为冲突授权发成功或失败回执。 */
xiaotai_err_t xiaotai_cloud_service_bind_receive(
    xiaotai_cloud_service_session *s,
    uint32_t timeout_ms,
    xiaotai_cloud_service_grant_ref *out,
    xiaotai_cloud_service_bind_reason *reason);
xiaotai_err_t xiaotai_cloud_service_bind_read_identity(
    xiaotai_cloud_service_session *s,
    xiaotai_cloud_service_grant_ref ref,
    xiaotai_cloud_service_identity *out);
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
 * NO_MEM（host 满箱或分配失败、ESP 预检或原生 -2）   NO_MEM         XIAOTAI_CLOUD_SERVICE_NOT_SENT
 * 准入 INVALID_STATE 已观察断线                      FAIL           XIAOTAI_CLOUD_SERVICE_NOT_SENT
 * ESP 原生 -1（含分配失败）、写失败或可能已发        FAIL           XIAOTAI_CLOUD_SERVICE_UNKNOWN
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
 * 必填，hw_rev、family 可空。配置提供字段，云服务编码。 */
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

#ifdef __cplusplus
}
#endif
