# 开发工具

在仓库根目录运行常用命令，把 `<board-id>` 换成实际板卡 ID。

```bash
python3 tools/build.py --list-boards
python3 tools/build.py --board <board-id>
```

### 安装 ESP-IDF v6.1.1

`bash tools/setup_esp_idf.sh` 的目标参数只接受 `esp32s3`、`esp32p4` 或 `all`。`all` 仅安装前两者，无参数时退出码为 2。安装后运行 `. tools/activate_esp_idf.sh`。

C3、C6、S31 使用 ESP-IDF 自带的安装脚本。首次安装时检出 v6.1.1，已有同版递归检出可跳过克隆。按需保留逗号分隔的目标，后续终端使用同一工具目录并重新加载环境。

```bash
git clone --recursive --branch v6.1.1 https://github.com/espressif/esp-idf.git "$HOME/esp/esp-idf-v6.1.1"
export IDF_TOOLS_PATH="$HOME/.espressif-v6.1.1"
"$HOME/esp/esp-idf-v6.1.1/install.sh" esp32c3,esp32c6,esp32s31
. "$HOME/esp/esp-idf-v6.1.1/export.sh"
idf.py --version
```

### 共享工程应用验证包

3.0 ESP-IDF 共享工程覆盖 S3、S31、P4、C3 和 C6。只有 S3、P4、C3 和 C6 支持生成构建收据和单板验证 ZIP。ZIP 包含应用和符号等文件，不能替代发行整片 BIN。

满足下方版本和环境要求后，每次选择一块板，使用新的或空的输出目录。打包时传入同一次构建的 `build/` 子目录，供脚本核对收据。

```bash
python3 tools/build.py --board m5stack-cores3-lite --out output/cores3
python3 tools/package_validation_firmware.py --board m5stack-cores3-lite --build-dir output/cores3/build
```

环境和版本要求见[单板构建与验证包](../firmware/esp-idf/common/chips/README.md#单板构建与验证包)。

### 完整烧录包

打包时选择已经编译的板卡。当前 Python 缺少 `esptool` 时，脚本会加载与固件版本
匹配的本机 ESP-IDF 环境。

```bash
python3 tools/package_validation_firmware.py --board <board-id>
bash tools/check.sh
```

上述完整烧录包的打包命令目前只支持这三块板，要用 `--board` 写明是哪一块：

- `lckfb-esp32s3`
- `lckfb-bk7258`
- `mgkfb-bk7258`

打包读取并保留板卡工程的 `build/`。打包产物默认交付到
`output/validation/<产品版本>-candidate/<board-id>/`。
两块 BK7258 使用 `--release` 编译时，打包需传 `--beken-build-profile release`。
省略 `--board` 时，默认选择包含共享工程板卡，无法满足单板和显式构建目录要求，预检会在生成任何包之前拒绝该选择。

使用默认目录重打包时，旧交付归档到 `.local/firmware-history/`，同版本目录显示新包。

### 打包命令不支持的板

ESP-Mosaico V3（S31）不生成构建收据，不走单板验证 ZIP 流程。开发烧录只写 [`main_app` 应用槽](../docs/boards/espressif-esp-mosaico-v3/README.md#烧录)，保留出厂系统。

### 共享工程开发烧录

以下三块板可以直接使用编译产物，不要求先打包。按各板指南读回分区信息后，`tools/firmware/app_only_flash.py` 核对布局并打印烧录命令，不直接写板。

| 板卡 | 编译 | 烧录 | 应用文件 |
| --- | --- | --- | --- |
| Xmini-C3 V3 `xmini-c3-v3` | [编译](../docs/boards/xmini-c3-v3/README.md#编译) | [烧录](../docs/boards/xmini-c3-v3/README.md#烧录) | `xiaotai_app.bin` |
| 立创·实战派 ESP32-S3（3.0）`lckfb-szpi-esp32s3` | [编译](../docs/boards/lckfb-szpi-esp32s3/README.md#编译) | [烧录](../docs/boards/lckfb-szpi-esp32s3/README.md#烧录) | `xiaotai_app.bin` |
| 微雪 ESP32-P4 3.5 寸 `waveshare-esp32-p4-wifi6-touch-lcd-3-5` | [编译](../docs/boards/waveshare-esp32-p4-wifi6-touch-lcd-3-5/README.md#编译) | [烧录](../docs/boards/waveshare-esp32-p4-wifi6-touch-lcd-3-5/README.md#烧录) | `xiaotai_app.bin` |

板上的分区表和工程不一致时，`app_only_flash.py` 会拒绝，不要绕过。例如立创·实战派 ESP32-S3
装着早期 3.0 的单应用固件时就不能这样烧。这块板有两个应用槽，还要读回 `otadata`：工具写没在用的槽，
新固件没确认就重启时退回原来的固件。

## 环境、构建与打包

| 脚本 | 用途 |
| --- | --- |
| [setup_esp_idf.sh](setup_esp_idf.sh) | 仅为 S3、P4 配置 ESP-IDF 6.1.1 和工具链，参见[安装说明](#安装-esp-idf-v611)。 |
| [activate_esp_idf.sh](activate_esp_idf.sh) | 在当前终端加载项目所需的 ESP-IDF 环境，用 `. tools/activate_esp_idf.sh` 执行。 |
| [build.py](build.py) | 统一编译入口。可列出、校验和预览板卡构建命令，也可以实际编译。 |
| [package_validation_firmware.py](package_validation_firmware.py) | 3.0 ESP-IDF 共享工程按收据导出应用验证 ZIP，并在同一目录生成校验文件 `SHA256SUMS`。完整烧录包流程另含完整 BIN 和校验值，2.0.0 起同时导出 OTA BIN。 |

## 检查与发布验证

| 脚本 | 用途 |
| --- | --- |
| [check.sh](check.sh) | 运行仓库全量检查。提交前使用，也是主机 CI 入口。 |
| [thread_inventory.py](diagnostics/thread_inventory.py) | 双向核对 3.0 线程创建点与[登记表](../common/threads.json)，检查栈预算和优先级。 |
| [esp_idf_reconcile.py](firmware/platforms/esp_idf_reconcile.py) | 对比应用资源预算和 ESP-IDF 链接结果，逐项报告超过 15% 的偏差。 |
| [check_pr_ready.py](check_pr_ready.py) | 统一一键本地 PR 自查入口（`--base`、`--quick`、`--full`、`--json`），在推送与提 PR 前串联冲突预检、历史卫生、DCO/Refs、受保护路径、公开文档红线、C 内存护栏、测试缩水检测、Schema 尾随换行检测、板卡命名与核心门禁。 |
| [check_docs_redlines.py](check_docs_redlines.py) | 公开文档红线静态扫描：仅检查相对基线新增行，拦截内部跟踪清单、复查待办、排期/协作等待措辞、本机绝对路径与相对 Markdown 断链。 |
| [check_commit_hygiene.py](check_commit_hygiene.py) | 扫描已跟踪文件中的私钥、常见访问令牌、凭证文件和未登记二进制；发现即失败。 |
| [check_protected_paths.py](check_protected_paths.py) | 列出改动中的框架与契约路径。检查本身不失败，供 CI 打 `interface-change` 标签并写检查摘要。 |
| [github_guardrails.py](github_guardrails.py) | 上述两项关卡的共用匹配与扫描逻辑。 |
| [check_firmware_layout.py](check_firmware_layout.py) | 禁止新增按板固件目录；只允许共享工程、桌面样例和只能减少的迁移白名单。 |
| [check_dco.py](check_dco.py) | 检查 PR 提交是否带有与作者匹配的 DCO `Signed-off-by`。 |
| [check_licenses.py](check_licenses.py) | 检查第三方许可文件、`third_party/` 与 `vendor/` 变更是否登记，并拦截新增的 GPL/AGPL/SSPL 声明。 |
| [run_host_tests.sh](run_host_tests.sh) | 供 `check.sh` 调用，运行公共层和板级主机测试。 |
| [run_3_0_host_tests.py](run_3_0_host_tests.py) | 3.0 的 `port/` 与 `common/` 主机测试（`tests/host/`，ASan/UBSan 一遍、栈测量一遍）；在 Windows 上自动转到 WSL 跑。 |
| [generate_3_0_config.py](generate_3_0_config.py) | 3.0 清单驱动的 Builder：读 `board.json` 和 `product.json`，查兼容（板卡登记规则和 P1～P7），生成 C11 配置头和 CMake 组件列表；`--all --check` 比对已提交的生成文件。纯标准库，Windows 和 Linux 都能跑。 |
| [run_win_sample.py](run_win_sample.py) | 3.0 Windows 原生最小样例：先从样例清单生成配置头，再 zig cc 编译并按脚本核对 27 步（开头核对清单生成的产品和需求位，接着 20 步同板子开机自测，由真实 JSON 协议帧驱动 AI 字幕与来电仲裁，含 PCMA 8k 媒体回环、畸形帧与未知情绪词被拒，接着 6 步核对实时状态、通话行、AI 状态与最新字幕，最后 12 步走进程内信令链：`core/bridge` 发出带仓库 `VERSION` 真实版本的设备档案，信令帧驱动通话与 AI，`core/contacts` 认出设备和微信来电人，回执帧发回，被拒帧只计数，再 5 步只读现场诊断：`AT+VERSION` 带真实版本与构建号、`AT+STATUS` 报联系人数、`AT+MEM` 报开机阶段最低内存、`AT+HAL` 缺口为 0、不认识的 `AT+WIFI` 安全报错；其前一步 `api` 走业务 HTTP API 回环：绑定码、授权、登录、档案、联系人进簿，8 种故障各打联系人与登录 16/16 安全拒绝，前面还有 16 步多人对讲：AI 占麦克风时进不了房、按住说话与抢麦冲突、别人在说话时被拒、房间里来电转提醒与拒接留房、接听让出话筒、挂断回到收听、状态行显示房间，`AT+STATUS` 多报一行对讲状态；`video` 走 MJPEG 视频回环：一帧好帧收回，3 种坏帧（缺 SOI、缺 EOI、过短）全被拒，没有通话时说视频不通，共 64 步），`--play` 手动试玩。 |
| [run_linux_sample.py](run_linux_sample.py) | 3.0 Linux（POSIX）原生最小样例，一条命令在 Linux 或 WSL 上跑：从 `firmware/linux/xiaotai-linux-sample/` 的清单生成配置头，用系统 C 编译器在 `port/host` 上编出整个业务栈，按与 Windows 样例同一份脚本核对 64 步；`--play` 手动试玩，`--cc` 换编译器。 |
| [check_port_contract.py](check_port_contract.py) | 移植契约：按 Cortex-M33 硬浮点交叉编译全部可移植层（`common/`、`hal/src`、`net/` 可移植部分、`core/`、`app/`），把向外要的符号按声明头分成 OS、KV、Log、Time、Net、Board 六组，与 `port/contract.json` 逐个对照；出现原厂、RTOS、C++、POSIX 线程或未登记的符号即失败。`--report` 打印分组清单，`--json` 输出机器可读清单，`--write` 有意改动后重写契约。新芯片接入见 [docs/framework/porting-new-chip.md](../docs/framework/porting-new-chip.md)。 |
| [probe_m33.py](probe_m33.py) | Cortex-M33 硬浮点裸机编译 `common/`，审计全部外部符号（无 FreeRTOS/C++、移植函数与白名单一致），并给出对照 `platforms/beken/` 的缺口表。 |
| [run_c_sanitizers.py](run_c_sanitizers.py) | 在 ASan 和 UBSan 下运行产品核心测试。 |
| [product_coverage.py](product_coverage.py) | 用产品公开接口的测试衡量核心代码覆盖率。 |
| [check_esp_idf_i2c_driver_family.sh](check_esp_idf_i2c_driver_family.sh) | 由 ESP 工程构建调用，检查最终镜像是否混用了两套 I²C 驱动。 |
| [merge_esp_firmware.py](merge_esp_firmware.py) | 从已有的 ESP 验证 ZIP 重新生成完整烧录 BIN。常规打包自动执行合并。 |
| [release_firmware.py](release_firmware.py) | 校验候选包及双语说明，或发布现有正式草稿并同步下载索引。参见[正式发布流程](../docs/development/release-policy.md#正式发布与索引同步)。 |

### 线程与栈预算

运行 `python3 tools/diagnostics/thread_inventory.py`。检查器按源文件、创建 API、入口函数定位，报错附当前行号。
新增或删除创建点时同步维护 [common/threads.json](../common/threads.json) 的名称、层级、优先级、栈字节数和运行条件。
同一调用可能启动多个实例，作用域包装和端口转发也各有登记，不能把所有行直接相加估算并发占用。

- 扫描 `app/`、`core/`、`common/`、`net/`、`hal/`、`boards/`、`port/` 和 `firmware/*/{app,common}/` 的 C/C++ 源码、头文件与 `.inc`。排除测试、示例、生成物、第三方、遗留工程及独立开发中的 `port/byle/`、`firmware/byle/`、`app/lua_ui/`。
- 识别 `xiaotai_task_create`、`xiaotai_scope_start`、`xTaskCreate*`、`rtos_create_*thread` 与 `pthread_create` 的直接调用。新增创建 API 或包装方式时需补解析和测试。POSIX 线程使用入口名，系统默认值记为 `OS default`。
- 核对源码中的宏默认值、枚举和简单整数运算。动态配置保留表达式，按源码顺序列出多分支或覆盖值，选择条件见 `condition`。静态扫描不展开板级 sdkconfig、函数式宏或间接调用，也不测量栈高水位。

### 对比 ESP-IDF 链接结果

选择同一板卡、产品、功能和 TiRTC 配置的预测与产物。下列命令分别使用 GNU ld 输出段、组件报告和固件 CI 的 `size.json`。

```bash
python3 tools/firmware/platforms/esp_idf_reconcile.py generated/budget.json build/xiaotai_app.map
python3 -m esp_idf_size --archives --format json2 build/xiaotai_app.map > components.json
python3 tools/firmware/platforms/esp_idf_reconcile.py generated/budget.json components.json
python3 tools/firmware/platforms/esp_idf_reconcile.py generated/budget.json size.json --iram-bytes 65536
```

- 从 `total` 扣除 `components.reserved` 和 `components.partitions`。原有 `ram_bytes` 只预测内部 RAM 合计，表中展示 IRAM、DRAM 实测分项并按合计判定。有独立规划时可用 `--iram-bytes` 指定其中的 IRAM 字节数（示例值为 64 KiB），余额归 DRAM。也可直接提供包含 `flash_bytes`、`iram_bytes`、`dram_bytes`、`psram_bytes` 的 `total`。
- 兼容旧版 `idf.py size-components --format json` 的逐库段表和新版 `json2`。原始 map 和组件表按 Flash 段与可加载的 RAM 段估算镜像，排除 BSS、noinit 和占位段。CI 汇总优先使用 `bin_bytes`，其次为 `total_size`。共享内存中的指令段归 IRAM，数据段归 DRAM。没有链接外部 RAM 段时 PSRAM 计零。运行时分配的栈、帧缓冲和堆不会出现在链接段内，因此偏差需要结合运行时测量解释。
- 差值为链接字节数减预测字节数。绝对差值超过预测的 15% 返回 1，恰好 15% 通过。零预算仅接受零占用。全部通过返回 0，输入错误返回 2。

## 生成资源

| 脚本 | 用途 |
| --- | --- |
| [legacy/generate_product_font.py](legacy/generate_product_font.py) | 为 2.x 产品生成 LVGL 中文字形及常用符号。原命令 [generate_product_font.py](generate_product_font.py) 仍可使用。 |
| [legacy/generate_ui_icons.py](legacy/generate_ui_icons.py) | 为 2.x 产品生成微信通话图标及 PNG 预览。原命令 [generate_ui_icons.py](generate_ui_icons.py) 仍可使用。 |

## 子目录

本地鱼缸首版使用 [aquarium.py](aquarium.py) 导入/导出数据文件和运行实际 C 核心的双端模拟；操作与真实硬件边界见[首版说明](../docs/product/aquarium/11-local-mvp.md)。它不连接真实 RTC，也不刷写设备。

[script_app.py](script_app.py) 构建和校验 XAP1 应用包，并经本地 USB 控制台分块安装。启动、回退及双板测量步骤见[脚本候选](../docs/product/aquarium/13-script-app-candidate.md)。

| 目录 | 内容 |
| --- | --- |
| [firmware/](firmware/) | 板卡注册、构建号及镜像校验模块，由编译和打包入口调用。`firmware/app_only_flash.py` 核对后只打印写应用槽的命令；`--board-partition-table` 再对照从板上 0x8000 读回的分区表（魔数、MD5、目标槽偏移与容量、相邻分区），不合就拒绝并写明差多少字节。有两个应用槽的板还必须给 `--board-otadata`，工具据此写没在用的槽，并生成可退回的 `otadata`。 |
| [连续实测](diagnostics/board_runs.md) | S3、P4 单板和双板、Web 与 App 场景回放、连续 50 次与脱敏逐轮报告。 |
| [diagnostics/](diagnostics/) | 可复用的音频追踪、通话链路分析、采集导出和 CoreS3 缓存配置诊断。`diagnostics/board_check.py` 是 3.0 固件的实板验收：只发固件已有的 AT 命令，逐项给通过条件和时限，默认只读，重启、联网、麦克风、摄像头、通话要用 `--grant` 分别放行；不带 `--port` 只列出验收项。不烧录，记录里的网络、地址和设备号已打码。 |
| [tests/](tests/) | 受版本控制的仓库检查和主机回归测试。 |
| `.local/diagnostics/` | 位于仓库根目录的一次性脚本、串口日志和抓包，Git 已忽略。 |

完整规则见 [参与开发](../CONTRIBUTING.md#工具目录)和[本地固件产物](../docs/development/release-policy.md#本地固件产物)。
