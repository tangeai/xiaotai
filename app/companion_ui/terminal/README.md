# 伴侣终端界面

[中文](README.md) · [English](README.en.md)

[前景循环](foreground.c)在安装显示表面的任务上处理本地控制和输入。[终端适配器](projector.c)把输入交给共享伴侣页面，通过 [ui_core](../../ui_core) 驱动 [lcd480 主题](../../ui_themes/lcd480)。[本地控制台](console.c)从[快照](snapshot.c)读取状态，向界面契约提交动作。

## 字体和许可

终端直接编译 [LCD 组件资源](../../ui_themes/lcd_kit/assets/lcd_assets.json)，无需下载或生成字体。[安装包](../../../port/linux/rv1106/scripts/package.py)随附[字体许可和来源记录](../large/assets/fonts)及[界面来源说明](../large/third_party/ui-notices.md)。其中的旧表情代码和字体生成记录仅用于追溯。当前构建输入见 [LCD 组件清单](../../ui_themes/lcd_kit/CMakeLists.txt)。

## 主机回放

在仓库根目录执行以下命令。将环境变量 `XIAOTAI_HOST_LVGL9` 设为 LVGL 9.5.0 源码根目录。方屏回放使用内存显示表面，本地控制台回放也可在未安装 LVGL 的主机上运行。

```sh
python3 tools/tests/test_companion_assets.py
cmake -S tests/host -B .local/terminal -DXIAOTAI_HOST_SANITIZE=ON
cmake --build .local/terminal --target companion_local_controls companion_large_panel
ctest --test-dir .local/terminal --output-on-failure -R '^companion_(local_controls|large_panel)$'
```
