// SPDX-License-Identifier: MIT
#pragma once
/* ④a 的标准帧适配口。装配方挂接④b的帧函数，业务层只使用控制口。 */
#include "xiaotai/cloud_service.h"
#include "xiaotai/media_frame.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t audio_stream;
    uint8_t video_stream;
    xiaotai_frame_sink_t downlink;
} xiaotai_cloud_media_bridge_options;

/* 每轮 rtc_start 接纳后由同一工作线程串行绑定一次。装配方为 RTC 和媒体管线
 * 使用同一非零、全进程不复用的 generation。绑定复制选项，两个流号分别用于
 * 音频和视频的收发。downlink 可直接传 xiaotai_media_submit，仅上行时传 NULL。
 * 从启动接纳到连接成功后均可绑定，成功将上行接收函数写入 out_uplink，
 * 可直接传给 xiaotai_media_take。
 * 该函数按调用传入的代次定位绑定，不能将旧帧改标为新代。
 *
 * 空指针参数或零代次 INVALID_ARG，非当前会话或代次、未启动或重复绑定
 * INVALID_STATE，切换或排空中 BUSY，资源不足 NO_MEM。失败清空可写输出，
 * 不变更已有绑定。绑定前或未连接时不转发帧。绑定后仅本代 CONNECTED 期间
 * 开放帧交付。断开、IDLE 或销毁先关闭准入，丢弃未发送帧，等待在途借用和
 * 回调退出后再解除绑定，之后才可报告 CLOSED、IDLE 成功或销毁成功。
 * 调用方保证下行函数在排空前有效。迟到的上行调用返回 INACTIVE。
 *
 * 帧函数遵守 media_frame.h 的并发与借用规则。按方向、按种类各一个调用者，
 * 各路可并发，不在中断调用，不阻塞、不重入控制口或帧口。每次一整帧，
 * 描述符和数据只借至回调返回，无论成功失败均由生产方收回，不转移所有权。
 * 上行 OK 表示整帧已复制入有界队列，由④a的 RTC 所有者发送，不保证送达。
 * 无效参数或帧 INVALID，旧代或已关闭 INACTIVE，繁忙或满队列 AGAIN，
 * 其他故障 FAILED。不部分接纳、不隐式重试。上行接纳后的发送失败按 RTC
 * 故障结束并排空，不能静默丢弃后继续发依赖帧。下行由④a同步调用 downlink，
 * 按实际格式和流号匹配，保留时间戳与关键帧标记。不支持的帧、未挂载或接收
 * 失败均整帧丢弃。此入口固定使用 8 kHz PCMA，上行 160 字节、下行 1..320 字节。
 * H.264 首帧以及丢帧后须从带参数集的关键帧恢复，MJPEG 每帧均为关键帧。 */
xiaotai_err_t xiaotai_cloud_media_bridge_bind(
    xiaotai_cloud_service_session *s,
    uint64_t generation,
    const xiaotai_cloud_media_bridge_options *options,
    xiaotai_frame_sink_t *out_uplink);

/* 与 bind 共用一次绑定机会、线程、代次、借用、排空和视频规则。
 * 按值固定本代格式，装配方须与同代媒体管线选择一致。零值等同 bind。
 * 格式不改变流号、订阅、设备能力上报或会话模式，不开启已禁用的方向。
 *
 * 仅接受 media_audio_format.h 定义的组合。16 kHz A-law 上行与固定
 * 20 ms Opus 下行仍要求 alaw_16k_up_opus_16k_down。若显式协商了
 * UP_OPUS_16K（每包 20 ms）或 DOWN_OPUS_16K_PACKET（每包至多
 * 120 ms），须具备 opus_16k_duplex，未选用的方向保留 PCMA。
 * DOWN_TAGGED_PCMA_OR_OPUS 仅配合 UP_PCMA_8K，要求后端同时支持
 * PCMA 和 opus_16k_duplex。每帧只按明确的编码标记接收 8 kHz PCMA
 * 或 16 kHz 变长 Opus，沿用各自的校验规则。两种单格式选择保持严格。
 * 在 READY 后绑定。后端能力快照尚未就绪返回 BUSY，未明确支持该组合
 * 返回 NOT_SUPPORTED，不得降级。未知值或非法组合返回 INVALID_ARG。
 * 失败清空可写的 out_uplink，不占用绑定机会，不改变已存在的绑定。
 *
 * 音频 key 必须为 false。上行只接收本代上行标记，FRAME_ALAW_16K
 * 恰为 320 字节，错标或错长在入队前返回 FRAME_INVALID。下行同时匹配
 * 连接、流号和实际编码，不符则整帧丢弃。FRAME_OPUS_16K 原样转交一个
 * 非空变长包，解码时长由④b校验。不得按字节数推断编码或改标。 */
xiaotai_err_t xiaotai_cloud_media_bridge_bind_audio_profile(
    xiaotai_cloud_service_session *s,
    uint64_t generation,
    const xiaotai_cloud_media_bridge_options *options,
    xiaotai_media_audio_pair_t formats,
    xiaotai_frame_sink_t *out_uplink);

/* 在与绑定相同的工作线程串行查询本代首选的双向 16 kHz 音频组合。
 * 只读、非阻塞，可重复查询，不占用绑定机会，不改变已绑定格式或开启任何方向。
 * 仅以当前会话、本代实际进入 READY 时发布的有效能力快照为准。
 * 终止批次补发的 READY / CONNECTED 仅保留事件顺序，不能据此重新准入。
 *
 * 成功按值写入 out_formats。同代结果固定，优先 opus_16k_duplex 对应的
 * UP_OPUS_16K / DOWN_OPUS_16K_PACKET，否则仅在明确支持
 * alaw_16k_up_opus_16k_down 时返回 UP_ALAW_16K / DOWN_OPUS_16K。
 * 调用方须对同代媒体准备、绑定和协商使用一致的组合。成功不代表已连接、
 * 已协商或获准上行，不延长会话生命周期。
 *
 * s 或 out_formats 为空、generation 为零返回 INVALID_ARG。非当前会话或代次、
 * 未启动、已取消、已终止或正在排空返回 INVALID_STATE，优先于就绪判断。
 * 本代仍在启动或能力快照尚未就绪返回 BUSY。有效快照对两种组合均不支持时
 * 返回 NOT_SUPPORTED，不得降级。失败时清零可写的 out_formats，不能将
 * 该零值当作选中了默认 PCMA。 */
xiaotai_err_t xiaotai_cloud_media_bridge_query_audio_profile(
    xiaotai_cloud_service_session *s,
    uint64_t generation,
    xiaotai_media_audio_pair_t *out_formats);

#ifdef __cplusplus
}
#endif
