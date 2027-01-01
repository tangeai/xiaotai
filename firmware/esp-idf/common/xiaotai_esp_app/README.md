# xiaotai_esp_app · ESP-IDF 3.0 共享工程入口

本组件的 [CMake 配置](CMakeLists.txt)负责链接启动入口。[共享工程](../../app/CMakeLists.txt)构建仓内 `companion` 产品时，根据板卡显示与触摸能力选择界面。可在输出目录的 `project/generated/xiaotai_3_0.cmake` 中核对 `XIAOTAI_UI_STACK`：

| 默认值 | 板卡 |
|---|---|
| `lvgl` | 立创实战派 S3、CoreS3-Lite、微雪 P4 3.5 寸和 4.3 寸、微雪 C6 AMOLED 1.8 V2、ESP-Mosaico V3（480×480 方屏） |
| `status` | Xmini-C3 V3（单色屏和按键） |

`lvgl` 构建引入 LVGL 9.5.0 和[小钛界面工厂](../../../../app/companion_ui/src/companion_start.c)，由组装根绑定界面，运行时再匹配主题。仅当绑定返回 `NOT_SUPPORTED`、`INVALID_SIZE` 或 `NO_MEM` 时回退到状态面板。若注册时引擎已经初始化，启动中止。视频画布分配失败时保留小钛界面，缺少硬件加速时使用软件绘制。界面选择与是否链接 TiRTC 是两件事，取库和验证包要求见[芯片配置](../chips/README.md#单板构建与验证包)。

核对小钛界面时，设备和微信联系人按双方能力提供语音、单向或双向视频选项。分别检查呼出回铃和来电振铃；群组对讲按住发言，来电时释放发言。表情预览和“关于与固件升级”按可用动作展示，出现升级页不代表已启用云端 OTA。

## 早期基础应用流程

以下为早期自检与三页签状态屏的记录，不是上述共享工程的默认启动步骤：

1. 板子的 `boot` 钩子（如 ESP32-S31 Mosaico 的启动契约）；
2. `xiaotai_hal_init()` 启动板表，对照产品需求位打印缺什么；
3. 零件检查：屏（测试画面、背光、一次触摸）、音频（采集电平、功放关着放静音）、板子的 `camera_checks` 钩子（如 P4 的摄像头和 H.264 编码器）、主按键；
4. 启动框架：身份引擎、网络引擎、通话、AI 对话、对讲、桌面样例、信令桥；跑桌面样例自测、通话与 AI 计数、设备档案帧、通话媒体（`media_check.c`）、信令桥、对讲和对讲媒体（两项媒体检查要真麦克风和喇叭，产品需求位里没有音频时打印 `skipped, not in the product's needs`；对讲媒体前后比可用堆，只有变少才算失败，别的任务同时释放内存造成的增加不算），再跑板子的 `business_checks` 钩子（如 P4 的通话视频）；
5. 可选 TiRTC 构建（工程传入 `XIAOTAI_TIRTC_DIR`）多一行 `tirtc check`，只初始化再释放；常驻在线后，同一个会话任务（`live_ai.c`，一次一个会话）按需跑 AI 对话、对讲房间和设备互呼：`AT+ROOM [START|TALK|LISTEN|LEAVE]`（分配或新建房间 → 连接令牌 → WHIP → `join_room` → 按住说话 `set_mic_state` → 在场心跳 → 离开）、`AT+CALL [DIAL|VIDEO <设备>|ANSWER|REJECT|HANGUP]`（VIDEO 经板子的视频钩子 `video_start/next/done/stop` 把摄像头 H.264 走流 11 发出，对端要关键帧时强制关键帧，摄像头与编码器在 TiRTC 启动前打开；呼叫 `/v1/call/request`，对方以 TiRTC 连回本机；接听 `/v1/call/device/info` 取令牌后 P2P 连主叫并发应答命令；挂断先在连接上发结束命令再走服务，对端已先结束时服务回 40400 视为已挂断；状态屏在 AI 对话接通后仍支持主按键提交（`submit_speech`）；`AT+ROOM` 打印房间号与本机建房口令供另一台设备加入）。命令主题的整条消息由 `live` 模块交给会话任务，微信通道的消息一律丢弃，`AT+CALL DIAL` 只认通讯录里的设备；来电时标题栏按钮变「ANSWER」，按钮与主按键可接听。常驻在线后状态屏切成触屏产品界面（`app/status_panel` 的 `touch_ui.h`，纯 C、主机可测，只在画面变化时整屏重画；文字是 UTF-8，ASCII 用 5×7 点阵，中文用 GB2312 全集 7012 个 16×16 单色字形，由 `tools/generate_status_panel_cjk.py` 从仓库里的 Noto Sans CJK 16px 字库转出，约 230 KB，Flash 紧的产品设 `XIAOTAI_STATUS_PANEL_CJK=OFF` 不编入，缺字画成「?」并计数）：底部三页签「AI 对话 / 联系人 / 对讲」；AI 页把 AI 的整句回答按整字折成三行；AI 页可开始或结束对话，采用云端自动断句，显示字幕与情绪；联系人页只列设备联系人（不列微信联系人），点 CALL 真呼叫，通话中显示对方名、时长、挂断与视频开关；对讲页建房、点一下开始说话再点一下停、离开；任何页来电弹全局浮层，接听先结束当前会话再接入通话，拒接（`/v1/call/reject`）留在原页；`AT+CALL FIND <设备>` 打印该设备在联系人页的序号供自动化点击，`AT+AI` 附一行 `+UI:` 统计绘制次数、最慢毫秒、命中与未命中的点击。`AT+UI` 打印 `+UI-TEXT:`（本固件是否带中文字形、累计与当前画面用中文字形画出的字数、因缺字画成「?」的字数），`AT+UI SHOT <y>,<行数>` 把当前画面从第 y 行起最多 64 行按像素明暗打成 `#`/`.`，只读看帧。初次设置页（空白新板）替代三页签显示：网络引擎的配网门户开着时自动显示「第 1 步：连接 Wi-Fi」，热点名大号字、配网地址和门户状态（验证中、密码不对、保存中、已保存）；「第 2 步」绑定页显示大号绑定码与等待秒数、绑定成功。已设置好的板用 `AT+SETUP [WIFI|BIND|GRANT|OFF]` 演练这两页：WIFI 显示本板门户会开的热点名与地址，BIND 用 `core/cloud` 的绑定状态机对 `net/api` 本机回环服务申请绑定码，GRANT 送回环授权显示绑定成功，OFF 或点「结束演练」回到原页；演练不开热点、不发出设备、不写存储。AI 对话：主按键短按、状态屏标题栏右侧的「AI TALK / HANG UP」按钮、串口 `AT+AI START|STOP|SUBMIT`（另有 `AT+KEY`、`AT+TOUCH x,y` 走按键和触屏同一路径，方便自动化；这几条控制命令由 L6 在只读诊断之外处理，不进 `at_diag`）；喇叭放音时打开功放、音量 65%，上行先过回声消除（`hal/drivers` 的 `echo_canceller.h`，esp-sr AEC，参考取 ES8311 回采声道）；每次对话：取 AI 令牌（`net/api`）、TiRTC 以 WHIP 连 AI 并订阅音频、命令通道发 `start_session`（`net/api` 的 `cloud_ai_wire.h`）、25 秒里麦克风 16 kHz 转 PCMA 上行、下行 PCMA 回 16 kHz 经 PSRAM 队列低音量放音、AI 字幕驱动 AI 对话上状态屏，最后 `end_session`、断开、停止并释放 TiRTC，打印到达间隔与放音断档；
6. 联网检查：等地址，跑板子的 `net_up` 钩子（如 P4 读协处理器身份），指纹、五次只读 GET 发现地址（地址由钩子表的 `discovery_url` 给，留空跳过）、业务 API 回环自检，然后断开；
6.5. 联机检查（`live_check.c`，检查后设备**常驻在线**：MQTT 保持连接、每 30 秒心跳，网络检查不再断网；断网演练先停 MQTT 再断 Wi-Fi，不留传输错误）：只有设备自己存了环境地址（早先固件 `ep-set` 写在 `service_env/ep_base`，只读）才跑，内置地址从不登录。对时、取该环境的服务列表、用已存身份签名登录拿 MQTT 令牌、MQTT 上线并每 15 秒心跳保持 60 秒以上、断网一次后客户端自己重连并再发一次心跳、只读拉一次联系人；不打印地址、身份和令牌；
7. 信令检查（`signaling_check.c`），实时状态屏检查（`status_screen.c`；产品需求位里没有触摸时不要求轮询过触摸，T1 单色屏板即如此）；
8. 留在控制台，提供只读诊断以及在线样机的本地会话操作。

## 双机对讲

两台已上线设备先调低音量。一台执行 `AT+ROOM START`，没有分配时创建房间；进入 talking 后在本机查 `AT+ROOM`。另一台用 `AT+ROOM JOIN <六位房间号>,<四位口令>`，不带尖括号。只使用刚创建的临时房间，不在工单或公开日志粘贴口令。JOIN 失败不会自动新建另一个房间。

核对双方房间号相同。发言方用 `AT+ROOM TALK`，结束后 `AT+ROOM LISTEN`，再换另一方。双端分别用 `AT+ROOM LEAVE` 退出。`+ROOM-MEDIA` 的 up、down 是会话帧数，signal 是解码后含绝对值超过 32 的样本的下行帧数。混音器在无人发言时也持续发帧，不能仅根据 down 增长断定另一方的声音已送到。

产品信息（板名、需求位、版本）读各工程 `generated/xiaotai_product_config.h`：本组件按工程编一次，头文件目录取自所在工程。组件由 `tools/generate_3_0_config.py` 按板清单选入（ESP-IDF、带屏、带网的板），在 [`../../xiaotai_components.cmake`](../../xiaotai_components.cmake) 登记为 `xiaotai_esp_app`。
