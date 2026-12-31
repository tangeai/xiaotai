# Companion terminal UI

[中文](README.md) · [English](README.en.md)

The [foreground loop](foreground.c) handles local controls and input on the task that installed the display surface.

The [terminal adapter](projector.c) feeds input to the shared companion pages and drives the [lcd480 theme](../../ui_themes/lcd480) through [ui_core](../../ui_core). The [local console](console.c) reads [snapshots](snapshot.c) and submits actions through the UI contract.

## Fonts and licenses

The terminal compiles the checked-in [LCD assets](../../ui_themes/lcd_kit/assets/lcd_assets.json) directly. It needs no font download or generation step.

The [installer](../../../port/linux/rv1106/scripts/package.py) includes [font notices and provenance](../large/assets/fonts) and the [UI notices](../large/third_party/ui-notices.md).

References to the retired expression engine and generated fonts document their origins. The [LCD component](../../ui_themes/lcd_kit/CMakeLists.txt) lists the current build inputs.

## Host replay

Run these commands from the repository root with the environment variable `XIAOTAI_HOST_LVGL9` set to the LVGL 9.5.0 source directory. The square replay uses an in-memory display. The local controls replay can also run without LVGL.

```sh
python3 tools/tests/test_companion_assets.py
cmake -S tests/host -B .local/terminal -DXIAOTAI_HOST_SANITIZE=ON
cmake --build .local/terminal --target companion_local_controls companion_large_panel
ctest --test-dir .local/terminal --output-on-failure -R '^companion_(local_controls|large_panel)$'
```
