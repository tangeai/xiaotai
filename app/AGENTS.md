# app/ · ① 界面与交互

先读根目录 [AGENTS.md](../AGENTS.md) 与 [PRD v2.1](../docs/framework/architecture/prd-framework-architecture.md) 第 5.1、6 节。检查用 [layer-l1-app](../skills/layer-l1-app/SKILL.md) 与 [product-ui](../skills/product-ui/SKILL.md)。

## 可做

- 原生 C 界面组件、受限 Lua 编排、输入到已注册动作的映射、布局与交互降级。
- 只消费界面契约中的动作、只读状态与事件；切换界面时拉取业务快照。
- 无屏产品通过本层发出提示音请求与指示灯状态。

## 不可做

- 不保存权威业务状态，不直接调用 HTTP、MQTT、TiRTC。
- 不操作 HAL 句柄、网络或文件系统；Lua 不做逐帧像素绘制。
- 不出现芯片名、器件型号或按板分支。
- 不修改 `core/`、`net/`、`hal/`、`port/`、`firmware/` 或其他层实现。

## 本层接口

- 界面契约生成的动作与状态快照口。
- 公共基础公开头、LVGL 渲染底座与可选 Lua 沙箱。

## 验证

- 主机或桌面仿真预览界面与交互。
- 行为变更走红绿回归，并运行 `bash tools/check.sh`。
- 涉及实板显示、按键或触摸时，未实测项记「待实板验证」。
