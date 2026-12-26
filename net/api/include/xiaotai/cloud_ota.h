// SPDX-License-Identifier: MIT
#pragma once
/* ④a 云服务：仅本机双槽 3.0 系列主固件。② 负责准入与仲裁；
 * 不支持单槽、2.x 跨升、界面包或协处理器。 */
#include "xiaotai/cloud_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 操作结果独立于端口错误码。下文省略 XIAOTAI_CLOUD_OTA_ 前缀。 */
typedef enum {
    XIAOTAI_CLOUD_OTA_OK = 0,          /* 下载完成或取消成功；查询不返回 OK */
    XIAOTAI_CLOUD_OTA_NO_UPDATE,       /* 服务明确表示无更新 */
    XIAOTAI_CLOUD_OTA_AVAILABLE,       /* 唯一交付候选的结果 */
    XIAOTAI_CLOUD_OTA_BUSY,            /* 准入冲突或排空中 */
    XIAOTAI_CLOUD_OTA_MISMATCH,        /* 响应、候选元数据、长度或摘要不符 */
    XIAOTAI_CLOUD_OTA_TIMEOUT,
    XIAOTAI_CLOUD_OTA_CANCELLED,
    XIAOTAI_CLOUD_OTA_INVALID_ARG,     /* 必填指针为空、零代次、输入格式或范围错误 */
    XIAOTAI_CLOUD_OTA_INVALID_STATE,   /* 未登录、关闭、引用或代次无效 */
    XIAOTAI_CLOUD_OTA_NOT_SUPPORTED,   /* 无证书校验、流式传输或增量摘要能力 */
    XIAOTAI_CLOUD_OTA_NOT_ALLOWED,     /* 端点或重定向违反信任策略 */
    XIAOTAI_CLOUD_OTA_NO_MEM,
    XIAOTAI_CLOUD_OTA_TRANSFER_FAILED, /* 连接、证书验证、服务错误或传输中断 */
    XIAOTAI_CLOUD_OTA_SINK_FAILED      /* 分块接收方拒绝 */
} xiaotai_cloud_ota_result;

/* 本机档案：board_model 为烧录目录 slug，非构建 id；family 与版本线分开。
 * 字符串非空，容量含 NUL，不截断。构建号和本机允许的镜像字节上限均为正。 */
typedef struct {
    char board_model[48], chip_model[48], firmware_family[48], firmware_version[24];
    uint32_t build_number, max_image_bytes;
} xiaotai_cloud_ota_query_fields;

/* 不透明引用仅在原会话、原登录代、本次查询有效，不持久化或跨会话复用。
 * 只读快照归调用方；真实候选与下载地址由会话私有保存，不信任回传副本。 */
typedef struct { uint64_t opaque[2]; } xiaotai_cloud_ota_ref;
typedef struct {
    xiaotai_cloud_ota_ref ref;
    uint64_t generation;
    char firmware_version[24];
    uint32_t build_number, image_bytes;
    uint8_t sha256[32];
} xiaotai_cloud_ota_candidate;

/* 按需在调用方专用可阻塞工作任务同步串行执行查询和下载，不在界面、框架
 * 主调度、ISR 或回调中调用。沿用 cloud_service 会话准入、连接与端点管理，
 * 不建全局实例或平行 HTTP 通道。调用方保证所有调用返回前会话存活，输入
 * 与上下文借至返回，输入输出不得重叠。timeout_ms 为 1..600000 的单次
 * 单调总预算，包含回调；超时封闭结果，不因分块续期，清理可晚于截止。
 *
 * 查询和下载只用原始可信 HTTPS 端点，逐次校验证书链及主机名。禁止明文、
 * 降级、猜测还原已改写地址或失败回退；重定向上限 0，拒绝全部 3xx。
 * 设备认证仅限会话的可信查询服务。下载（包括同源、对象存储及 CDN）绝不
 * 传设备密钥、登录 token、签名头或其他设备认证信息，不继承查询认证。
 * URL、凭据与签名不交业务或日志。缺必要能力时关闭相应操作，不绕过校验。
 *
 * generation 由调用方按会话分配，非零严格递增，不回绕复用。新查询一经
 * 接纳即废止旧候选，即使无更新、失败或取消也不回填；BUSY 不置换。
 * 仅 AVAILABLE 写出候选，其他返回清零可写 out。重登及销毁废止旧引用。
 * 候选须与本机板型、芯片、固件系列完全一致；双方均为三段数字 3.0.x，
 * 按数值比较版本，同版再比较正构建号，只接受严格更新。要求有效的完整
 * 32 字节 SHA-256（非全零）和 1..max_image_bytes 的长度；缺失、溢出、
 * 歧义或不兼容均 MISMATCH，不能视为 NO_UPDATE。 */
xiaotai_cloud_ota_result xiaotai_cloud_ota_query(
    xiaotai_cloud_service_session *s, uint64_t generation,
    const xiaotai_cloud_ota_query_fields *in, uint32_t timeout_ms,
    xiaotai_cloud_ota_candidate *out);

/* 同一下载任务内同步顺序回调，offset 从零连续递增，bytes 非零，data
 * 只借至回调返回。接收方须有界返回，不重入会话或等待取消方；非 XIAOTAI_OK
 * 即中止，不再投递。分块仅为暂存数据，末块也不是完成通知。 */
typedef xiaotai_err_t (*xiaotai_cloud_ota_chunk_fn)(
    void *ctx, uint32_t offset, const uint8_t *data, uint32_t bytes);

/* ctx 可空。下载前校验引用、代次、有效期（如有）、快照全部业务字段，
 * 按查询原始约束复核私有候选及地址；失效、篡改或不符均不发请求。
 * 下载接纳即消费候选，失败须重新查询。不缓存整包；仅成功响应的镜像体
 * 可交付，先检查声明长度（如有）和每块剩余空间，禁止越界或计数回绕。
 * 仅完整传输、分块全部接收、累计字节数和增量 SHA-256 均匹配且未取消、
 * 未超时才返回 OK。任何返回后均无回调。④a 不操作分区或切换系统，
 * 传输 OK 不代替 ⑦ port/ota.h 的 Flash 回读与镜像合法性验证。 */
xiaotai_cloud_ota_result xiaotai_cloud_ota_download(
    xiaotai_cloud_service_session *s, const xiaotai_cloud_ota_candidate *candidate,
    xiaotai_cloud_ota_chunk_fn chunk, void *ctx, uint32_t timeout_ms);

/* 仅此控制操作允许从另一可阻塞任务并发撤销指定 OTA 代，不得在回调内取消。
 * 与准入、回调入口、终态提交同序裁决。匹配在途查询、待下载候选或在途
 * 下载时，先锁存取消、废止候选并封闭回调入口，再请求中断，等待已准入
 * 回调全部退出才返回 OK。原在途调用只能返回 CANCELLED，迟到响应丢弃；
 * OK 不代表原调用已返回，仍须等待其返回才能释放借用对象或开始下一轮。
 * 无在途操作时可预取消尚未准入的新查询代（高于已接纳或预取消的最高代）：
 * 锁存后返回 OK。最近取消代的查询或下载返回 CANCELLED，不发请求、不交付；
 * 重复取消同样等待静默后返回 OK。更旧的失效代、已提交终态或错代返回
 * INVALID_STATE，不影响其他代。查询已交付候选时只撤销候选，不改写查询结果。 */
xiaotai_cloud_ota_result xiaotai_cloud_ota_cancel(
    xiaotai_cloud_service_session *s, uint64_t generation);

#ifdef __cplusplus
}
#endif
