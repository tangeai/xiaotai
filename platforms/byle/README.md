# platforms/byle

百里 ACE86S（BR28 / pi32v2 / uC-OS-II）平台适配层。职责与 `platforms/beken`
相同：把 `product/` 的稳定 C 接口映射到百里 SDK，只在这里出现 SoC、RTOS、
网络栈、音频算法和 TiRTC 的细节。

## 目录

| 目录 | 作用 |
|---|---|
| `runtime/include` | 与 `platforms/beken/runtime/include` 同签名的公共头 |
| `runtime/src` | 会话编排、音频、TiRTC、网络、存储、时间、日志、指标 |
| `net/` | `xiaotai_net_port`：杰理 lwip 语义收口（int-ms 超时、连接超时、单 fd 探测） |
| `osal/` | `byle_osal`：以 Beken `rtos_*` 同名函数映射到 uC/OS-II |
| `src/` | 板级音频 adapter、无屏 UI、单键输入、指示灯 |
| `compat_include/` | 让从 beken 复制的源码零改名编译的兼容头（`common/bk_err.h` 等） |
| `third_party/tirtc/` | `libTiRTC_comb.a`、`libwebrtc_nosctp.a`、头文件与 manifest |

## 杰理 lwip 五条规约

1. 禁止 `select/poll/lwip_select/lwip_poll`；等待只用阻塞 `recv` 或
   `xiaotai_net_wait_readable`。
2. `SO_RCVTIMEO/SO_SNDTIMEO` 只传 `int` 毫秒，禁止 `struct timeval`。
3. 一条 socket 一个任务一个阻塞点；fd 上限 55。
4. DNS 由平台补 `dns_setserver`；`getaddrinfo` 失败要重试。
5. `SO_KEEPALIVE` 无效；用 MQTT PINGREQ、`TCP_KEEPALIVE` 和 GWKA 三件套。

## 唤醒与麦克风交接

空闲时百里 KWS 引擎独占 ADC；唤醒命中后先停 KWS，再调用
`xiaotai_app_request_ai_start()`。会话结束（owner 回到 NONE）后
`xiaotai_wake_resume()` 重新启动 KWS。KWS 只提供唤醒事件，百里的云端 AI、
TTS、UI 和命令词逻辑不启用。

## 构建

本平台没有独立 CMake 工程。`firmware/byle/br28/ace86s-xiaotai/tools/build.sh`
校验 SDK 的四个 `XIAOTAI-APP` include 块后，调用百里全局
`make pre_build && make -j4`。源码通过 ASCII junction
`C:\xiaotai-src` 和 SDK 内 `apps/bylesdk/xiaotai_app` 进入编译。
