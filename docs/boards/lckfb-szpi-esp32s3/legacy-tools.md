# 实战派 2.x 工具与 3.0 测试对照

[返回开发板说明](README.md) · [2.x 工具目录](../../../firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai/tools/) · [3.0 板卡清单：lckfb-szpi-esp32s3](../../../boards/lckfb/szpi-esp32s3/board.json)

**仓库主机脚本直接调用 10 项，旧工具目录实际跟踪 43 个文件。** 其中有 10 个直接入口、20 个构建策略脚本、6 个串口工具、3 个转发或定位脚本、4 个源码或夹具。下表文件名均相对 `lckfb-esp32s3` 旧工程的工具目录，分类不重复。

“仍用”指现有调用或读取关系；“待迁”指应在 3.0 核实或补足的行为，不是照搬旧脚本；“可退役”指仅随 2.x 消费方一起退出。三者不是实板结论。[3.0 主机测试](../../../tools/run_3_0_host_tests.py)按组件运行 CTest，不会自动接管这些断言。

## 仓库主机入口：10 个仍用

[tools/check.sh](../../../tools/check.sh) 调用 [tools/run_host_tests.sh](../../../tools/run_host_tests.sh)，后者用 `szpi_tools` 逐项执行以下 7 个 Python、3 个 Bash 脚本。Python 脚本均导入本地 `repository.py`；标注 C 的用例还需主机 C 编译器。旧共享组件位于 [platforms/esp-idf/components](../../../platforms/esp-idf/components/)。

| 直接入口 | 旧断言与依赖 | 3.0 对照与去留依据 |
|---|---|---|
| `test_voice_reliability.py` | C 回放 `starter_runtime`、产品、媒体及 `platform_client`；还加载声学脚本回放日志 | [会话测试](../../../core/live/tests/live_business_test.c)覆盖连接拒绝、抢占、挂断；[事件日志](../../../common/eventlog/tests/eventlog_events_test.c)只对应部分诊断。预录交接、应答音、MQTT 生命周期和唤醒窗口需分别核对，待迁 |
| `test_release_assets.py` | 查 `product/assets` 的 WAV 格式、二维码摘要、模型与头文件副本、CMake 嵌入和禁用目录 | [大屏资源测试](../../../tools/tests/test_companion_assets.py)引用同一二维码，不证明固件嵌入。共享资源校验待迁；仅旧工程的副本检查可退役 |
| `test_captive_portal_contract.py` | 静态查 `wifi_manager` 的 DNS 先绑定再建任务、HTTP 注册错误处理、DHCP 通告且不误发选项 114 | [DNS](../../../net/tests/captive_dns_test.c)测启动失败，[门户](../../../net/esp-idf/tests/portal_platform_test.c)测 UDP/53 绑定和注册失败，[Wi-Fi](../../../net/esp-idf/tests/wifi_driver_test.c)查 DHCP 选项。核清启动顺序和选项 114 反例后，旧文本匹配可退役 |
| `test_station_identity.py` | C 抽取旧 `app_main.c` 的 S3 与 P4 分支，查 MAC 来源、格式、客户端 ID 和失败不改输出 | [新驱动](../../../net/esp-idf/wifi_driver.c)读 STA MAC，旧 S3 用 `esp_read_mac`；[链路](../../../net/tests/link_test.c)和[旧身份回放](../../../core/cloud/tests/live_start_legacy_identity_test.c)不证明两端取值一致。跨目标失败与兼容用例待迁 |
| `test_voip_task_cleanup.py` | C 回放 `starter_runtime` 的 WHIP 任务，成功、失败、队列满、空请求均查释放和 WithCaps 删除 | [RTC 后端测试](../../../net/rtc/tirtc/tests/rtc_tirtc_test.c)不测[任务端口](../../../port/esp-idf/os.c)的栈回收；异常退出资源配对待迁 |
| `test_contact_entry.py` | C 回放 `starter_product` 联系人行和右键，只进详情不拨号，空列表无动作 | [状态屏](../../../app/status_panel/src/live_screen.c)有直接提交拨号动作的路径；待迁的是目标映射和防误拨，先明确两种入口的交互语义 |
| `test_screen_event_lifetime.py` | 静态查 `starter_product` 仅在 LVGL 初始化时注册一次全屏回调，重绘只清子项 | [状态屏测试](../../../app/status_panel/tests/live_screen_test.c)走输入与绘制，不是同一对象树。旧注册语句检查可退役，换页后单击不重复触发需另核 |
| `test_audio_resampler.sh` | C 链接 `starter_media_common`，16→8 kHz 查直流、正负交替输入抑制、拆块与整块一致 | [媒体测试](../../../core/media/tests/media_test.c)查直流和桥接后 6 kHz 衰减；奈奎斯特输入及分块逐样本比对待迁至 [down2](../../../core/media/src/resample.c) |
| `test_camera_sensor_policy.sh` | C 编译旧 `starter_media_camera_policy.h`，收 GC0308、GC2145，拒 OV2640 | [DVP 驱动](../../../hal/drivers/camera/esp-idf/camera_dvp.c)传入板表的两个 PID，[芯片端口](../../../port/common/camera_dvp.c)校验实际标识。[原厂桩测试](../../../port/esp-idf/tests/camera_dvp_idf_test.c)覆盖主选、备选和不匹配 |
| `test_jpeg_collector.sh` | C 编译旧 `starter_media` 内的收集器和测试，查分块、空结束回调不丢帧、越界拒绝 | [软件 JPEG](../../../port/esp-idf/codec_jpeg.c)改为整帧编码，不再接收分块结束回调。[长度回放](../../../port/esp-idf/tests/codec_jpeg_length_idf_test.c)验证编码器报成功时，恰好满容量可交付，零、负值及超容量均报错且交付零字节，下一帧仍能成功 |

## 旧工程构建：20 个策略脚本仍用

[旧 CMake](../../../firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai/CMakeLists.txt) 在 ELF 的 `POST_BUILD` 执行下表全部脚本，还复用上表的相机和 JPEG 两项，共 22 项。另调的仓库级 I2C 驱动族检查不在本目录。`LINK_DEPENDS` 匹配目录下全部 `.sh`，不等于逐个执行。

构建以外还要区分脚本执行、源码读取和新工程依赖：

- 仓库 `tools/check.sh` 直接执行 AEC 策略；主机发现的 [板级适配测试](../../../tools/tests/test_szpi_board_adapter.py)另用 Bash 执行 I2S 策略。
- [平台组件测试](../../../tools/tests/test_esp_platform_components.py)读取下表标 **读** 的五项和上表的语音可靠性脚本，检查共享客户端路径，并读旧主机转发脚本检查转发目标。读取不是执行。
- [共享工程](../../../firmware/esp-idf/common/xiaotai_esp_app/CMakeLists.txt)挂接状态屏、媒体、网络和可选 RTC；[S3 默认配置](../../../firmware/esp-idf/common/chips/esp32s3/sdkconfig.defaults)与旧工程不同。下表的“可退役”只针对旧实现的固定约束。

| 策略脚本 | 旧依赖与检查 | 3.0 对照与去留依据 |
|---|---|---|
| `check_aec_policy.sh` | 旧板配置、媒体、重采样及锁文件：esp-sr 2.4.7、麦克风与参考槽、双工及编解码 | [S3 依赖](../../../firmware/esp-idf/common/chips/esp32s3/main/idf_component.yml)锁 2.6.1；[AEC 测试](../../../core/media/tests/aec_test.c)之外，板级通道与各业务采样率待迁 |
| `check_i2s_resource_policy.sh` | `board_adapter.c` 与旧媒体共用 I2S0 时钟、收发资源 | [ES8311 驱动测试](../../../hal/drivers/tests/audio_es8311_idf_test.c)使用测试配置；待按本板生成参数核并发开停与共享时钟 |
| `check_audio_capture_policy.sh` **读** | 媒体、启动、平台和 RTC：MIC1、发送返回值、发现地址、TLS、发送缓冲与背压 | [音频驱动](../../../hal/drivers/esp-idf/audio_es8311.c)与 [RTC 适配](../../../net/rtc/tirtc/src/rtc_tirtc.c)分层；发送仍认非负值，缓冲按 SDK 和外存分档，采集与背压用例待分开迁 |
| `check_downlink_audio_policy.sh` | 旧 RTC、媒体和控制台：订阅代次、解码、播放、阻塞、写失败及铃声抢占 | [媒体音频](../../../core/media/src/audio.c)与会话分工；各阶段失败及可观测性待迁，不能只看收帧数 |
| `check_camera_realtime_policy.sh` | 默认及生效配置、旧媒体：相机任务 CPU1、目标 8 fps | 共享 S3 默认配置为 `CONFIG_CAMERA_CORE1=y`，本地媒体相机任务也绑定 CPU1。实战派 H5 对讲查看目标 12 fps，通话 8 fps，实际帧率与网络并发待实板验证 |
| `check_media_cpu_fairness_policy.sh` | 旧媒体和语音循环让出 CPU，保护双核空闲任务看门狗 | 新媒体与 JPEG 驱动分离；负载下调度和看门狗检查待迁 |
| `check_memory_placement_policy.sh` **读** | 旧配置、启动、平台和媒体：内外存分配、相机 DMA、动态 Wi-Fi TX | 共享 S3 默认静态 TX、DMA 上限 8 KiB；内存预算待按新配置迁，旧 TX 断言可退役 |
| `check_realtime_connect_memory_policy.sh` **读** | 旧会话和平台：连接预留、WHIP 栈、MQTT 释放与恢复 | [共享启动](../../../core/cloud/assembly/live_start.c)和会话测试区分有无外存；并发连接失败后的资源恢复待迁 |
| `check_ai_stack_policy.sh` | `objdump` 从 ELF 估算旧会话、AI 和 TLS 调用链栈预算 | 新会话任务栈与旧符号不同；待按新调用链核预算，主机栈配置断言不能代替目标栈余量 |
| `check_tirtc_thread_stack_policy.sh` | 旧 SDK 包装器、链接选项和 `nm` 查线程栈下限 24 KiB | [新 RTC 构建](../../../net/rtc/tirtc/CMakeLists.txt)需按实际 SDK 核线程栈；旧包装符号检查可退役 |
| `check_tirtc_startup_order_policy.sh` | `app_main.c`、旧 RTC：控制台先于媒体、RTC 先于平台、轮询超时 | 共享启动与 RTC 适配分开；故障恢复入口、启动内存及轮询约束待迁 |
| `check_product_touch_i2c_policy.sh` | 旧显示与产品源码：FT5x06 复用新驱动的 I2C0 总线 | [板表生成](../../../tools/firmware/board_codegen.py)传入总线；待核触摸复用同一实例，旧 API 匹配可退役 |
| `check_backlight_polarity_policy.sh` | 旧板头和显示源码：GPIO42 低有效、固定电平 | 板表声明极性和 GPIO 模式，[显示测试](../../../hal/drivers/tests/szpi_s3_board_display_test.c)查开关电平；旧源码匹配可退役 |
| `check_product_ui_policy.sh` | `starter_product` 首页、表情、文案及 UI 任务参数 | 共享状态屏不是原 LVGL 布局；旧字符串可退役，交互按状态屏用例核 |
| `check_binding_prompt_policy.sh` **读** | 平台、产品、媒体及启动：订阅后播报、验证码显示、重复次数和日志保密 | [绑定测试](../../../core/cloud/tests/live_binding_test.c)不等于播放测试；播报时序和不泄露验证码待迁 |
| `check_wifi_provisioning_policy.sh` | `wifi_manager` 和产品：开放热点、DNS、门户与成败提示 | [门户测试](../../../net/tests/portal_test.c)和状态屏分测；错误与重试提示待核，旧文案可退役 |
| `check_time_sync_policy.sh` **读** | 平台、启动和配置：双 SNTP、持久化覆盖、认证前同步与时区 | [时钟端口](../../../port/esp-idf/clock.c)与 S3 的两个服务器槽位不证明覆盖值、回退和认证顺序；行为待迁 |
| `check_session_priority_policy.sh` | 旧运行时、产品和语音：接听抢占、房间恢复、队列满松键停发 | 对照会话测试和[资源租约](../../../common/framework/tests/resource_lease_test.c)，忙时松键与恢复顺序待迁 |
| `check_voice_intent_policy.sh` | `starter_voice`、唤醒后端：Voicute 最新窗口、拒过期结果、不用 MultiNet | [唤醒配置](../../../core/media/sense/third_party/voicute-kws/wake_profiles.json)描述模型配对，不证明运行时启用；窗口与过期用例按实际后端迁 |
| `check_wake_image_policy.sh` | `nm` 查 ELF 中模型与后端符号，排除 MultiNet 和旧加载器 | 旧符号可退役；若选用唤醒，须核最终镜像与所选模型，不以配置代替 |

## 其余 13 个文件

六个串口脚本直接运行都依赖 pySerial。除声学日志回放外，未见仓库主机入口调用它们。3.0 命令以[控制台实现](../../../app/desk_console/src/live_commands.c)和[共用应用说明](../../../firmware/esp-idf/common/xiaotai_esp_app/README.md)为准。

| 文件 | 入口、依赖与去留 |
|---|---|
| `check_ai_connect_hil.py` | 发 `ai-start` 查连接和发出请求；待迁到 `AT+AI START`，区分[已发送与已接受](../../../core/live/src/live_session_ai.c) |
| `check_voice_boot_hil.py` | 复位后查版本、MultiNet7、内存预留和联网日志；与旧 Voicute 镜像策略已不一致，固定标记可退役 |
| `check_wake_acoustic_hil.py` | **仍用**：语音可靠性脚本通过 `runpy` 加载并模拟串口，回放 MultiNet 命中、会话匹配与负样本；不代表声学通过。脱离该依赖后旧日志解析可退役 |
| `hitl_downlink_audio_status.py` | 通话中轮询 `status`，解析旧媒体和下行计数；待按新诊断字段迁，写入 I2S 不证明听得清 |
| `monitor_device.py` | 按旧关键词过滤日志，可选复位；通用采集可复用，旧过滤表可退役，不是自动验收 |
| `serial_console_command.py` | 发送单条命令并回显；传输可复用，新 AT 命令与响应判定待迁，退出码不判业务成功 |
| `run_host_tests.sh` | **仍用**：旧板说明的兼容入口，转发至仓库主机脚本，不是另一套测试；与平台组件测试的读取关系一并解除后可退役 |
| `repository.py`、`repository.sh` | **仍用**：供上述 Python 和部分 Bash 脚本按 `boards/schema/board.schema.json` 向上找仓库根；随最后一个调用者退役 |
| `test_audio_resampler.c` | **仍用**：重采样脚本的主机用例，随数值断言迁，不是独立门禁 |
| `test_camera_sensor_policy.c`、`fixtures/esp32_camera/sensor.h` | **仍用**：相机脚本的主机用例与模拟 PID，迁两正一反后旧夹具可退役 |
| `test_voicute_model.cpp` | 独立 C++ 入口，需 TFLM Schema、模型、`head.h` 和后处理头；查张量、算子、坏包与量化，未见自动调用。按选用模型迁结构测试，不等于推理或识别率 |
