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
 * 失败均整帧丢弃。PCMA 上行 160 字节、下行 1..320 字节。H.264 首帧以及
 * 丢帧后须从带参数集的关键帧恢复，MJPEG 每帧均为关键帧。 */
xiaotai_err_t xiaotai_cloud_media_bridge_bind(
    xiaotai_cloud_service_session *s,
    uint64_t generation,
    const xiaotai_cloud_media_bridge_options *options,
    xiaotai_frame_sink_t *out_uplink);

#ifdef __cplusplus
}
#endif
