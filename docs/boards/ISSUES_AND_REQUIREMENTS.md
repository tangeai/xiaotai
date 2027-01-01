# 旧版板卡故障与复现方法

下表用于比对历史症状。先按[开发板目录](README.md)确认板卡、修订和固件。旧版测试结果只适用于原镜像，不能推断 3.0 的故障或验收状态。

| 板卡与历史范围 | 症状与证据边界 | 如何复查 |
|---|---|---|
| [微雪 P4 4.3 英寸](waveshare-esp32p4-touch-lcd-43c-v10/README.md)，1.0.0 build.87、build.112 | 微信视频帧率低，设备互呼曾因积压停发上行。C6 版本查询超时无法证明卡顿原因 | 分开复现两种业务，记录两端的 C6 版本、积压、接收、解码、送显和音频溢出计数。先查[媒体诊断](../development/MEDIA_PIPELINE_DIAGNOSTICS.md)，不要仅凭超时更新 C6 |
| 立创 ESP32-S3，[独立工程](lckfb-esp32s3/README.md) | 文档标称 GC0308，实物曾探测到 GC2145。弱网下画面流畅度随接入点变化 | 记录模组丝印、探针、信号和队列统计，分别检查重连和双讲回声。3.0 使用[另一板卡 ID](lckfb-szpi-esp32s3/README.md) |
| [立创 BK7258](lckfb-bk7258/PORT_STATUS.md)，1.0.0 | 曾出现待机冻结和近距离回声。音频呼叫和 H5 摄像头上行是不同场景 | 分别记录待机心跳、连续呼叫、挂断重拨、双讲及切换后的资源占用。构建容量不能代替 Flash 器件实测 |
| [M5Stack CoreS3-Lite](m5stack-cores3-lite/FREEZE.md)，build.41 | 歌曲波形恢复的反馈未覆盖短句丢字、收音和播放期打断 | 用同一镜像分别录制单讲、双讲和插话，对齐设备采集与服务端识别结果 |
| [觅感 BK7258](mgkfb-bk7258/VALIDATION.md)，v1.0.2 | 配网页地址已修正，弹窗仍取决于终端探测。历史通话结束后曾有线程退出告警 | 连接设备热点后手动打开 `http://192.168.6.1`。重复呼叫和挂断，记录任务数和内存回收，避免将一次成功视为长稳结论 |

按[测试指南](../../tests/README.md)记录源码提交、镜像哈希、操作时长和脱敏日志。双机测试分别记录两端身份和麦克风、摄像头状态。声学、网络恢复和长期稳定性需在实板上复现。

## English summary

Use the [board directory](README.en.md) to match each hardware revision and image. The older P4 video stalls, S3 camera differences, BK7258 freezes or call teardown warnings, and M5 audio symptoms are historical observations.

Record both endpoints and image hashes before reproducing a fault. These observations do not establish 3.0 hardware results.
