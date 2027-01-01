# 实战派 S3 与微雪 P4 4.3C 连续实测

[需求 #1376](https://github.com/tangeai/xiaotai/issues/1376) 的入口是 [board_runs.py](board_runs.py)。
在仓库根运行。Python 3.10+，演练只用标准库。每条命令只跑一组。默认无设备访问。

```bash
run=tools/diagnostics/board_runs.py
d=.local/diagnostics
python3 "$run"
python3 tools/tests/test_board_runs.py
python3 "$run" --simulate --case p4.s3.video.answer --count 50 --out "$d/demo"
python3 "$run" --simulate --case s3.p4.rejoin --fault 1362 --count 2 --out "$d/busy"
```

最后一条预期退出 1。看 `busy/report.json` 的 `first_bad` 和对应的 `001.jsonl`。
第一轮先 BUSY，限时查询后自行恢复，严格成绩仍失败。第二轮成功，末段 1。
`--simulate` 用虚拟时钟和一对 [FakeBoard](../tests/fake_board.py) 驱动相同的动作、轮询、断言和报告。
[回放](../tests/run_replay.py) 是按故障特征合成的最小脱敏序列，不连接账号。

| --fault | --case 示例 | 要定位的证据 |
|---|---|---|
| 1355 | p4.web.view | tlsf_free 断言，立即停组 |
| 1356 / busy | p4.app.view / s3.ai | 查询无首答超时 / 连续 BUSY 到限时 |
| 1357 | p4.s3.video.answer | 接通后 STATUS 期间看门狗 |
| 1358 | s3.web.reconnect | 动态画面恢复，收听选择丢失 |
| 1359 | p4.ai | 启动失败码和未进入 active |
| 1360 | s3.app.view | 返回列表超时 |
| 1361 / reset | s3.soft / s3.ai | USB 失联 / 非预期复位 |
| 1362 | s3.p4.rejoin | 离房立即首查 BUSY，后续变空闲 |

## 实测前

仅在专用、已获准的测试环境操作。确认串口空闲，关闭其他监视器，排除外来呼入，确认可操作范围包括该组用到的麦克风、摄像头、重启或网络中断。不要在生产账号、真实联系人或已有房间上运行。无需烧录或改绑定。严重故障未排除前仅回放对应路径。

1. 在独立环境安装 `python3 -m pip install pyserial`，需要 POSIX 和 lsof。硬复位另装 esptool。两板已运行带 AT 的固件、已绑定且联网，首页可见。用 `python3 -m serial.tools.list_ports -v` 对照实物和授权清单。S3 使用原生 USB，P4 使用 USB Single Serial。打开串口本身也可能使部分硬件重启。若已确认允许接入启动，给对应板设置 attach_boot 为 true。首轮在发命令前单独观察这一次启动和 contacts 成功日志。默认遇到重启即停。
2. 复制 [样例](board_runs.example.json) 到 `.local/diagnostics/lab.json` 并限制为本人可读。按需填 s3/p4 的 port、usb（枚举序列号）、elf（实刷 ELF 的 64 位十六进制 SHA-256）、commit（对应固件完整提交）、slot（预期启动偏移，如 `0x20000`）。工具逐轮核对板型与 ELF，提交号由操作者据构建记录填写。启动槽只在重启组读启动日志，缺失即失败。
3. 查看和互呼要填对应板的 id，必须来自逐台核对的专用绑定清单。互呼只填互为测试联系人的两台，先确认各自身份和对端可查，不能以通讯录顺序猜测。AT 只能核查本机不在自己的联系人中、对方在列表中，不能独立证明云端映射。房间用 P4 创建随机密码临时房，需允许两板加入、退出和清空临时分配。
4. 将本次批准的完整组名逐项填入 allow 数组，仅在完成以上核验后设 isolated 为 true。不要提交配置、原始串口记录、截图、音视频或自动化服务日志。

```bash
lab=.local/diagnostics/lab.json
python3 "$run" --live "$lab" --case s3.ui.menu --out "$d/menu"
python3 "$run" --live "$lab" --case p4.idle300 --count 50 --out "$d/quiet"
python3 "$run" --live "$lab" --case s3.p4.dial.answer --count 50 --out "$d/audio"
python3 "$run" --live "$lab" --case p4.s3.video.reject --out "$d/reject"
python3 "$run" --live "$lab" --case s3.p4.alternate --out "$d/room"
python3 "$run" --live "$lab" --case s3.web.reconnect --out "$d/web"
python3 "$run" --live "$lab" --case s3.app.view --out "$d/app"
python3 "$run" --live "$lab" --case s3.app.view --out "$d/app-retest"
```

每个目录必须全新。退出 0 表示选中组的自动检查每轮均通过，1 表示未达目标，2 表示参数、配置或启动错误。默认一次，50 次加 `--count 50`，P4 AI 累计对照可另跑 145 次。中断用 Ctrl+C。复测或人工复位后另开目录，禁止拼接成绩。

## 客户端

只接入本机专用且已登录的客户端，预先打开列表，保持前台。镜头对准持续运动的测试图。不要用权限弹窗、遮罩或动画控件作为视频区域。客户端接口变动时先单次验证。

- Web 安装 `python3 -m pip install playwright`。用隔离的 Chromium 测试配置启动本机 CDP，监听回环端口 9222。填 HTTPS origin 和 endpoint，唯一匹配页为该站点的 /devices。选择在线设备卡内的“实时查看”，取可见 canvas 的轨道缩略图变化和播放器时钟，退出核对列表。要求浏览器有 MediaStreamTrackProcessor。Web Audio 无可读媒体时钟时播放未知。
- App 安装 `python3 -m pip install Appium-Python-Client Pillow`。在 macOS 的专用 iOS 模拟器预装测试 App。启动带 XCUITest 驱动的本机 Appium 服务，限回环地址并关闭请求体日志。填 bundle、udid、endpoint。样例 XPath 是占位符，按当前版本辅助功能树替换。open 必须在唯一目标设备下定位查看按钮，包含该板完整 id。player 选稳定页面节点，connected 选连接指示，surface 选仅含远端画面的区域，on 和 off 分别是已开启、已静音时可见的控件，back 只选返回列表的按钮。默认不启动或重置被测 App，不自动接受权限。若没有独立视频节点，可将 surface 指向父节点，再在 app 配置中加 crop 数组，按左、上、右、下顺序填 0 到 1 之间的画面相对坐标，避开工具栏和提示文字。只在内存比较画面，节点不存在、歧义或换页时不可判通过。

## 判读

- `soft/hard` 分开核对主动重启、USB 同身份重新枚举、启动槽、显示刷新、六阶段和在线。首帧日志另列，像素计数无法证明人眼可见。空闲 `network` 和查看重连均确认离线后等待 3 秒，场景内只发送一次重连，按 [板检](board_cases.py) 检查六阶段。`ui` 每条路径独立，核对页面、回首页和刷屏增量。P4 增加时钟，未提供的页面不适用。
- `ai/interrupt/reuse/idle300` 分别保持、打断后再用、立即再用和无命令静置 300 秒再用。记录 active、停止和 idle。首次错误码只在固件可见时记录。
- `web/app` 的 view 开关收听，passive 在查看期间不主动查板，reconnect 和 muted 在原页分别保持开和关。保留前后分段结果，任一段画面变化不足则汇总为 insufficient_change，只有两段播放时钟都前进才记 clock_advanced。退出 6 秒内确认列表，再核对监听恢复和 idle。
- 互呼组首板为主叫，dial/video/sendonly/sendrecv 各自 answer 后挂断或 reject。下一轮重新拨号才能证明下一通可用。记录两端 STATUS 任务、内存和 uptime。请求不代替协商，缺 video_mode 或 video_dir 记未知。房间首板先说或先重入，alternate 轮流，overlap 重叠，rejoin 和 delayed 分别在离房后立即或延迟 350 毫秒查询。窗口 up/down 增量为板端观测，不能证明对端听到。
- `report.json` 预记中断，写完每轮再原子替换。按 case、镜像和批次读 attempts、success、best、tail、failed、interrupted。首个失败或中断见 first_bad，按 rounds[].evidence 查 UTC 时间、动作、回复、首答耗时、BUSY 次数、状态和清理。限时轮询沿用 #1363，关闭动作被拒或超时立即停组，已发关闭或处于 ending 的会话只等 idle。单板失联时仍独立清理健康对端。NET RETRY 未获成功回执时，收尾另记一次网络恢复尝试。异常复位、串口失联、看门狗、断言和清理未核实都会停组。natural 代表自行回稳，script_cleanup 是工具收尾。严重异常板停止发命令，需要人工核查，强杀也须人工复核四业务、网络、房间和客户端。
- 成绩只覆盖自动断言。信令、收发、动态渲染、播放器时钟、声学听感分列，未知项不计为音画通过。麦克风输入、触摸与物理按键、扬声器听感、回声和同步另需人工或外部测量。微信不适用。

## 两板报告示例

2027-01-01，固件 [44961b36](https://github.com/tangeai/xiaotai/tree/44961b36)，实战派 S3 revision 1.0.1（ELF 前八位 ea6ce524），微雪 P4 4.3C revision V1.0（1dd7950e）。以下为工具开发期间的独立实测批次节选，均只尝试一次。工具基线 c265ba24 的固件待实板验证。实际声音、光学显示和协商方向未知。

| case | 结果 | 最长 / 末段 | 逐轮记录摘录 |
|---|---|---|---|
| s3.ui.menu | 中断 | 0 / 0 | 首次接入启动被默认保护拦截，未操作 UI |
| s3.ui.menu | 通过 | 1 / 1 | 分离接入启动后 flush 45 → 81，errors 0 |
| p4.ui.menu | 通过 | 1 / 1 | 15.349 秒，终检 30 个任务 |
| s3.p4.dial.reject | 通过 | 1 / 1 | 24.272 秒发拨号，24.861 秒对端拒接，双端 idle，清理核实 |
| p4.s3.dial.answer | 通过 | 1 / 1 | 通话中 P4/S3 任务数 33/29，挂断后 30/25，两端 uptime 递增 |
| s3.web.view | 通过 | 1 / 1 | 17 帧、16 次变化，收听开关和列表返回核实 |
| s3.web.reconnect | 失败 | 0 / 0 | 收听丢失，见下表 |
| s3.app.view | 失败 | 0 / 0 | 首次控件定位不符，退出核实 |
| s3.app.view | 失败 | 0 / 0 | 修正定位后另跑一次仅 1 次画面变化，仍失败 |
| s3.app.view | 通过 | 1 / 1 | 再次独立复测 2 次变化，收听开关，返回列表 1.145 秒，重新监听，清理核实 |
| s3.app.reconnect | 失败 | 0 / 0 | 原页信令恢复，收听开变关。画面变化前 0 后 1，均未达 2 次，无法区分静态场景与冻结。已退列表并重新监听 |

Web 重连组的 report.json 显示 attempts 1、success 0、failed 1、interrupted 0、first_bad 1。
按 rounds[0].evidence 定位同批次 001.jsonl。以下仅摘录相对时间和非敏感字段。

| 秒 | 事件 | 观察 |
|---|---|---|
| 11.704 | before | 原页，18 帧、17 次变化，收听开 |
| 14.949 | AT+NET RETRY 回执 | OK |
| 16.945 | online | 六阶段完成 |
| 41.732 附近 | after | 同一页，18 帧、17 次变化，收听关，播放未知 |
| 42.372 | listener | 重新监听 |
| 42.935 | end | selection 失败，脚本退出后终检查验通过 |

每组样本数仅展示报告读法。连续 50 次、双向视频实测和各固件故障的验收须另行记录。
