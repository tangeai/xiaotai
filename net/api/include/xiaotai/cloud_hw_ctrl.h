// SPDX-License-Identifier: MIT
#pragma once
/* ④a P2P 硬件控制 v1。错误名省略 XIAOTAI_ERR_ 前缀。
 * [worker] 为可阻塞的工作线程，禁止从调度、实时线程或传输回调调用。 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/hw_ctrl_types.h"
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct xiaotai_cloud_service_session xiaotai_cloud_service_session;

#define XIAOTAI_HW_CTRL_CMD_ID 0x18004U
#define XIAOTAI_HW_CTRL_ACK_ID 0x18005U
#define XIAOTAI_HW_CTRL_ACK_JSON_MAX 4096U /* 线上字节数，不含 NUL */

/* 事件载荷为 xiaotai_hw_ctrl_cmd_t。只在当前 RTC 代 CONNECTED 至 ENDED 之间按接收
 * 顺序投递，与 AI_TALK 无关。订阅者须过滤迟到代次，普通订阅不接管回执。
 * ④a 在非实时路径逐包 DEBUG 记录七字段及连接代次，含每 250 ms 的 hold_ping，
 * 不限频、不合并。非法包丢弃并 WARN。日志只含安全字段，不输出凭证或原包。 */
#define XIAOTAI_EVENT_CLOUD_SERVICE_RTC_HW_CTRL "cloud.service.rtc.hw_ctrl"

/* [any] 两个纯编解码接口均同步、非阻塞，无 I/O。输入借至返回，读写区不重叠。
 * 空指针或零代次返回 INVALID_ARG，长度超限返回 INVALID_SIZE，分配失败 NO_MEM。
 * decode 仅解析前 len 字节，无二进制头或尾零，受 RTC 命令长度上限约束。
 * 要求单个 UTF-8 JSON 对象，恰含 req_id、control、field、action、value、
 * seq、ts 各一次。槽位与动作按枚举后缀的小写形式匹配，seq、ts 为无符号整数。
 * 非法格式、字段类型、未知槽位或动作返回 INVALID_RESPONSE。
 * 成功返回 XIAOTAI_OK，失败时将非空 out 清零。 */
xiaotai_err_t xiaotai_cloud_hw_ctrl_decode(
    const char *json, size_t len, uint64_t generation, xiaotai_hw_ctrl_cmd_t *out);

/* [any] 编码 control、req_id、active、ok 和可选 message。使用紧凑 UTF-8 JSON，
 * 只转义必需字符，使合法字段在最坏情况下仍能装入 RTC 单包。
 * 成功写入 NUL 结尾的 UTF-8，*out_len 为待发送字节数，不含 NUL。
 * 字段非法返回 INVALID_ARG，数组未终止、缓冲不足或超过 ACK_JSON_MAX
 * 返回 INVALID_SIZE。失败时非空 out_len 指向的长度清零。 */
xiaotai_err_t xiaotai_cloud_hw_ctrl_encode_ack(
    const xiaotai_hw_ctrl_ack_t *ack, char *out_buf, size_t out_cap, size_t *out_len);

/* [owner] 在事件分发中串行调用。cmd 仅借至返回，只可非阻塞复制投递。
 * 返回 true 表示已接管本条回执，交工作线程发送一次。返回 false 或无处理器
 * 时，④a 异步默认回执 ok=true，仅确认收到。两条路径互斥。 */
typedef bool (*xiaotai_cloud_hw_ctrl_handler_fn_t)(void *ctx, const xiaotai_hw_ctrl_cmd_t *cmd);

/* [owner] 非阻塞。每会话一个处理器，传 NULL 注销。ctx 可空，借至成功替换、
 * 注销或会话销毁。空会话 INVALID_ARG，回调中重入 BUSY，成功 XIAOTAI_OK。 */
xiaotai_err_t xiaotai_cloud_service_set_hw_ctrl_handler(
    xiaotai_cloud_service_session *s, xiaotai_cloud_hw_ctrl_handler_fn_t handler, void *ctx);

/* [worker] 串行发送，借用至返回，入队前复制。沿用 encode_ack 的校验及
 * rtc_send_command 的排队、超时、排空与错误约定。空会话 INVALID_ARG，
 * 非当前代或未连接 INVALID_STATE，队列满 BUSY，超过 RTC 单包上限 INVALID_SIZE。
 * 提交前复核代次，不分片、不跨连接重发。等待上限为会话 http_ms，TIMEOUT
 * 表示交付未知，XIAOTAI_OK 仅表示后端接受。 */
xiaotai_err_t xiaotai_cloud_service_send_hw_ctrl_ack(
    xiaotai_cloud_service_session *s, const xiaotai_hw_ctrl_ack_t *ack);

#ifdef __cplusplus
}
#endif
