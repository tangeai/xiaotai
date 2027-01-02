# 实战派 2.x 工具与共享工程测试对照

[返回开发板说明](README.md) · [板卡清单](../../../boards/lckfb/szpi-esp32s3/board.json) · [2.x 硬件证据](../lckfb-esp32s3/hardware-ir.json)

3.1 只登记 `lckfb-szpi-esp32s3`。复现旧固件及其构建后检查请使用 [v2.1.6 源码](https://github.com/tangeai/xiaotai/tree/v2.1.6)。历史镜像的设备型号、下载锚点和双槽分区布局仍用于兼容性回归。

## 旧工程的 10 个主机入口

[仓库主机脚本](../../../tools/run_host_tests.sh) 继续调用 [ESP 平台工具](../../../platforms/esp-idf/tools/) 中的 7 个 Python 和 2 个 Bash 入口。它们直接测试仍保留的共享组件。相机用例由板表和 DVP 驱动测试接管。

| 入口 | 现有覆盖 |
|---|---|
| `test_voice_reliability.py` | 预录交接、应答音、会话抢占、MQTT 生命周期、唤醒窗口、音频诊断与声学日志回放。日志回放需要 pySerial，无需串口实物。 |
| `test_release_assets.py` | 共享 WAV 格式、二维码摘要、唤醒模型及嵌入配置。随独立工程删除的资源副本不再参与比对。 |
| `test_captive_portal_contract.py` | DNS 绑定和任务启动次序、HTTP 注册失败、DHCP 通告。 |
| `test_station_identity.py` | S3 和 P4 的 MAC 来源、格式、客户端 ID 和失败时输出保护。 |
| `test_voip_task_cleanup.py` | WHIP 任务成功、失败、队列满和空请求时的资源释放。 |
| `test_contact_entry.py` | 联系人详情入口与空列表防误拨。 |
| `test_screen_event_lifetime.py` | LVGL 全屏回调只注册一次。 |
| `test_audio_resampler.sh` | 16→8 kHz 直流、交替输入抑制、拆块与整块一致性。 |
| `test_jpeg_collector.sh` | JPEG 分块、空结束回调、越界拒绝。 |
| 原 `test_camera_sensor_policy.sh` | [板卡测试](../../../tools/tests/test_szpi_board_adapter.py) 核对 GC2145、GC0308 标识，[DVP 端口测试](../../../port/esp-idf/tests/camera_dvp_idf_test.c) 回放主选、备选和不匹配。 |

## 共享工程的验证入口

- [板卡驱动测试](../../../boards/lckfb/szpi-esp32s3/tests/hal_drivers.cmake) 使用生成板表验证显示、触摸、背光及共享总线。[音频驱动测试](../../../hal/drivers/tests/audio_es8311_idf_test.c) 验证音频资源生命周期。运行 `python3 tools/run_3_0_host_tests.py`。
- [共享 AEC 检查](../../../platforms/esp-idf/tools/check_aec_policy.sh) 保留双工回采、重采样和编解码约束。旧工程的 SDK 锁、链接符号、任务参数、固定文案及构建后策略脚本随独立构建入口退场。
- [双槽升级测试](../../../tools/tests/test_s3_dual_ota.py) 与[仅刷应用测试](../../../tools/tests/test_app_only_flash.py) 使用[旧分区表](../../../tools/tests/fixtures/s3-dual-ota/partitions.csv) 比对生成结果、非活动槽与回滚行为。

主机测试不证明实板音质、调度余量或网络并发性能。实板记录与已知限制见[板卡说明](README.md)。
