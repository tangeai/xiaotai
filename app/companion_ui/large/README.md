# 伴侣大屏界面资源

[中文](README.md) · [English](README.en.md)

大屏布局复用[彩屏主题](../../ui_themes/lcd_kit/assets/lcd_assets.json)登记的 Noto Sans SC 和[产品二维码](../../../product/assets/qr/wx_xiaotai.png)。生成器只写入指定的本地目录，现有主题和其他板卡的构建保持原样。

## 本地生成

在仓库根目录运行。参考环境为 Ubuntu x86_64、Python 3.12、curl 和 venv。首次下载需要网络。已有[对应版本的字体](assets/fonts/manifest.json)时，可先将环境变量 `XIAOTAI_UI_FONT` 设为该 TTF 的路径。

```bash
python3 -m venv .local/companion-fonts
. .local/companion-fonts/bin/activate
python3 -m pip install --only-binary=:all: --require-hashes -r app/companion_ui/large/tools/requirements.txt
python3 app/companion_ui/large/tools/assets.py .local/companion-assets
python3 tools/tests/test_companion_assets.py
```

生成 24、28、36 像素常用字库、112 像素时钟字库、28 像素字幕补字和 `wechat_qr.h`。LVGL 9.5.0 编译时需要 `src/ui_fonts.h`、`LV_FONT_FMT_TXT_LARGE=1` 和 `LV_FONT_MONTSERRAT_24=1`。字幕使用 `ui_font_caption_28`，常用字回退到 `ui_font_28`。例如“欸”来自补字，“诶”沿用原字形。

## 校验与许可

生成器读入字体前会核对 SHA-256，生成后检查字形数量和[五个输出的校验值](assets/fonts/generated.json)。参考环境使用 Pillow 10.2.0、FreeType 2.13.2 和 RAQM 0.10.1。若其他光栅化环境产生不同字节，工具会警告并将实际版本和校验结果写入 `rendered.json`。输入、字形数量或参考环境输出不匹配会终止构建。

[字体清单](assets/fonts/manifest.json)和 [LVGL 内置字库清单](assets/fonts/lvgl-built-in-fonts.json)记录来源、版本和许可。交付字体时保留 [Noto Sans SC](assets/fonts/OFL-NotoSansSC.txt)、[Montserrat](assets/fonts/OFL-Montserrat-7.200.txt)、[Font Awesome](assets/fonts/OFL-FontAwesome-5.9.0.txt) 的版权声明和 [OFL 1.1 正文](../../../product/assets/fonts/noto-sans-sc/OFL.txt)。生成文件、字体原件和构建缓存只保留在本地。
