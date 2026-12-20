# hal/ · ⑤ 外设抽象与 ⑥ 跨芯片外设驱动

先读根目录 [AGENTS.md](../AGENTS.md) 与 [PRD v2.1](../docs/framework/architecture/prd-framework-architecture.md) 第 5.6、5.7、6 节。检查用 [layer-l4-hal](../skills/layer-l4-hal/SKILL.md)。新增驱动另读 [new-peripheral-driver](../skills/new-peripheral-driver/SKILL.md)。

## 可做

- `include/` 与 `src/`：统一逻辑外设接口、屏与触摸解耦、能力表汇总。
- `drivers/`：按器件型号注册的控制面驱动，只走 ⑦ 统一总线 API。
- 集成型芯片可由 ⑤ 直连原厂封装，对上仍提供同一套 ⑤ 层接口。

## 不可做

- `hal/include/` 不得泄露原厂 SDK 类型、句柄或引脚宏。
- ⑥ 层驱动不得 `#include` 原厂 SDK 或 RTOS 头文件，不得按芯片复制驱动。
- 驱动不做业务决定；中断与采播回调不加锁、不分配、不打日志。
- 不把产品功能或 UI 选择写进本层。

## 本层接口

- `hal/include/` 公开外设接口与 `board_ops`。
- ⑥ 向 ⑤ 注册的按型号构造器与器件目录元数据。

## 验证

- `python3 tools/build.py --validate`。
- 驱动须有模拟总线契约测试；运行 `bash tools/check.sh`。
- 采播、显示、按键未实测时记「待实板验证」。
