# 在 RV1106 上开发自己的产品

第一次修改可以让“功能菜单”多一个一键配网入口。这个改动只涉及一个按钮，用现成的扫描和配网服务，更新成功后看屏幕就能确认效果。

## 1. 准备一块可以更新的板子

1. 新板先按[首次全量烧录](flash.md)安装匹配 Ultra W 的基础系统。
2. 在 Ubuntu 按[从源码构建](build.md)准备幸狐 SDK、交叉编译器和 TiRTC 依赖，完成一次原样构建并保留安装包。
3. 按[安装与更新应用](deploy.md)装板。用 USB 正常启动开发板，打开“⋯ → 运行状态”，记录原版本的网络和服务状态。接下来的界面修改只需要更新应用包。

## 2. 改一个可以立即试用的功能

打开 [src/ui/app_ui.c](../src/ui/app_ui.c)，找到 `render_menu()`。页面右下方放着“视频监测”入口。假设你的产品需要用户经常换网，可以把这个位置改成“Wi-Fi 网络”。

```diff
-    button(u.screen,"视频监测",372,570,310,132,BUTTON,navigate_cb,VIDEO_MONITOR);
+    button(u.screen,"Wi-Fi 网络",372,570,310,132,BUTTON,navigate_cb,WIFI);
```

按钮文字决定用户看见的名称，最后一个参数决定点击后进入的页面。`navigate_cb()` 收到 `WIFI` 时请求扫描，再渲染已有的 Wi-Fi 页面。列表、密码输入、已知网络保存和忘记网络都沿用原有实现。示例文字已在项目其他页面使用，可以直接使用随仓的字体。

在 RV1106 应用目录可用下面的命令定位这几处代码：

```bash
grep -n -E 'static void (render_menu|navigate_cb)|app_network_request_scan' -- src/ui/app_ui.c
```

## 3. 编译、安装并验证

沿用第 1 步的 SDK 路径、TiRTC 路径和构建选项。从仓库根目录构建新版本：

```bash
python3 tools/build.py --board rv1106 --app-version panel-001
```

1. 使用新生成的普通 `.tar` 包按[板端安装步骤](deploy.md)更新应用。保留第 1 步的已知可用版本。板上通过下面的命令确认安装版本和运行状态。

   ```sh
   cat /userdata/luckfox-tirtc/current/RELEASE
   /etc/init.d/S95luckfox-tirtc status
   ```

2. 在屏幕上点“⋯”，确认右下方显示“Wi-Fi 网络”。点进去应能看到当前网络，稍后能看到扫描结果。点“返回”应回到功能菜单。
3. 回到首页点原有的 Wi-Fi 图标，两处入口应显示相同的当前网络。结束后再试一次点表情启动 AI，可以同时确认这次更新仍能进入原有业务。

## 4. 找到下一项需求该改的代码

| 想改什么 | 入口 | 代码之间怎样配合 |
| --- | --- | --- |
| 页面、图标、触摸手势、表情 | [触屏界面](../src/ui/app_ui.c)、[表情绘制](../src/ui/ui_expression.c) | LVGL 控件在 UI 线程创建和更新。页面用快照读取业务状态，将按钮事件交给产品层 |
| 增加一个业务按钮 | [界面快照与动作](../include/app_ui_model.h)、[产品状态](../src/services/app_model.c) | 参考音量滑块：拖动时只更新界面数值，松手提交 `APP_UI_ACT_VOLUME`；产品层在 `app_ui_submit()` 校验值并保存设置 |
| 网络配置、扫描和重连 | [网络服务](../src/services/network_service.c)、[网络接口](../include/app_network.h) | 页面发起请求，网络工作线程与系统网络服务交互，结果回到状态快照 |
| 接入新业务或处理设备动作 | [设备协议](../vendor/device-core/src/device_protocol.c)、[AI 会话](../vendor/device-core/src/tirtc_ai.c)、[应用服务](../src/services/) | 参考 `call_contact` 路径，从设备动作参数解析到业务执行，完成后返回真实结果。新增角色插件时，后台动作名和设备处理分支须一致 |
| 创建房间、通话和实时查看 | [房间](../vendor/device-core/src/tirtc_room.c)、[设备互呼](../vendor/device-core/src/tirtc_call.c)、[微信](../vendor/device-core/src/tirtc_voip.c)、[实时查看](../vendor/device-core/src/tirtc_stream.c) | 会话层负责信令、连接和媒体流；通话结束时释放当前会话持有的资源。给通话页面加操作时沿用现有会话校验，避免旧页面挂断新来电 |
| 更换摄像头、扬声器或屏幕 | [音视频适配](../src/rv1106_media.c)、[显示和触摸适配](../../../../../platforms/rk/src/display_fbdev.c) | 音视频适配调用瑞芯微媒体库，管理麦克风、播放、摄像头和编码。显示适配访问 framebuffer 和输入事件。驱动、传感器 IQ 和设备树在外部板级 SDK |
| 定制声音监测 | [采集](../src/services/recognition_capture.c)、[云端请求](../src/services/recognition_client.c)、[识别服务](../src/services/recognition_service.c)、[播报](../src/services/recognition_speech.c) | 本地采集决定何时上传，平台配置决定使用哪种识别能力，服务把结果交给页面和播放器。新增本地算法时通过已有采集接口共享数据 |

应用入口 [app_main.c](../src/app_main.c) 初始化各项服务。页面、产品逻辑、TiRTC 会话和硬件适配编进同一个 `luckfox-tirtc` 业务程序。安装包中的 `tirtcctl` 是该程序的本地控制入口，借助 Unix socket 查询运行中的实例；`tirtc-supervisor` 是独立的守护程序，由 [S95luckfox-tirtc](../scripts/S95luckfox-tirtc) 启动。开发板上查看状态时使用 `/userdata/luckfox-tirtc/current/bin/tirtcctl status` 或服务脚本，避免启动第二个业务实例争用摄像头和声音设备。

修改应用时在本仓库提交产品代码；升级硬件驱动或修改传感器设备树时，在配套幸狐 SDK 完成并重新生成基础镜像；更换 TiRTC 库时，在[功能与操作](features.md)列出的各通话路径重新验证协商、双向媒体和挂断后的页面恢复。

## 5. 公共产品逻辑和 RK 适配

[构建入口](../Makefile)直接链接仓库中的公共 C 实现。触屏提交操作，应用模型检查绑定与会话，设备运行时持有连接和媒体资源。以下测试均从仓库根目录运行 `bash tools/check.sh` 时执行。

| 行为 | 复用的接口与板端职责 | 主机回归 |
| --- | --- | --- |
| 微信快捷呼叫 | [联系人选择](../../../../../product/include/xiaotai_contacts.h)按平台顺序挑出首位微信联系人。模型把稳定 ID 送入现有呼叫流程，执行前重新核对授权。通讯录保留手动选择 | `test_default_video_call.py` |
| AI 自然结束 | [AI 协议](../../../../../product/include/xiaotai_ai_protocol.h)决定尾包等待和退出期限。板端停止上行，按会话代次检查队列和扬声器写入状态 | `test_rv1106_ai_end_drain.py` |
| 实时下行 | [实时媒体策略](../../../../../platforms/common/include/xiaotai_media_policy.h)限制包龄，队列满时优先丢旧包。AI 沿用自适应缓冲 | `test_media_queue_policy.py` |
| 多人房间 | [房间协议](../../../../../docs/product/ROOM_PROTOCOL.md)定义分配版本。仅分配通知和用户进入页面触发查询，续租独立进行 | `test_rv1106_room_assignment_policy.py`、`test_room_lease_lifecycle.py` |

首板保留 [Linux 会话适配](../vendor/device-core/src/)中的 TiRTC 回调、HTTP 工作线程和房间租约。当前尚未直接复用公共房间状态机。后续迁移要先用相同的乱序通知、退出与重连用例核对公共接口，再替换对应实现，避免同时维护两套连接状态。新增产品规则优先放在 `product/`，板级 GPIO、显示和媒体写入留在平台或固件目录。

[视频监测与告警](features.md#本地视频监测与微信告警)由用户单独开启。首页微信快捷呼叫不读取告警联系人。验证板卡接入时先测默认包，再单独核对 RKNN 运行库、模型和告警授权。两种包的实测范围见[首板探针记录](../../../../../boards/luckfox/pico-ultra-w/probe-report.hardware.json)。

[返回项目首页](../README.md)
