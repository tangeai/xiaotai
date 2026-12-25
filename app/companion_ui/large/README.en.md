# Companion display assets

[中文](README.md) · [English](README.en.md)

The large layout uses the Noto Sans SC source pinned by the [LCD theme](../../ui_themes/lcd_kit/assets/lcd_assets.json) and the [product QR code](../../../product/assets/qr/wx_xiaotai.png). Generation writes to the selected local directory. It does not change other themes or board builds.

## Generate locally

Run the commands from the repository root on Ubuntu x86_64 with Python 3.12, curl and venv. The initial download needs network access. For a cached copy, set `XIAOTAI_UI_FONT` to the TTF matching the [source manifest](assets/fonts/manifest.json).

```bash
python3 -m venv .local/companion-fonts
. .local/companion-fonts/bin/activate
python3 -m pip install --only-binary=:all: --require-hashes -r app/companion_ui/large/tools/requirements.txt
python3 app/companion_ui/large/tools/assets.py .local/companion-assets
python3 tools/tests/test_companion_assets.py
```

The outputs are 24, 28 and 36 px text fonts, a 112 px clock font, a 28 px caption supplement and `wechat_qr.h`. Use `src/ui_fonts.h`, `LV_FONT_FMT_TXT_LARGE=1` and `LV_FONT_MONTSERRAT_24=1` with LVGL 9.5.0. Captions start at `ui_font_caption_28` and fall back to `ui_font_28`. For example, the supplement supplies 欸 and the original set supplies 诶.

## Verification and notices

The generator checks the source SHA-256 before reading the font, then verifies glyph counts and the [five generated files](assets/fonts/generated.json). Reference builds use Pillow 10.2.0, FreeType 2.13.2 and RAQM 0.10.1. Different rasterizers may produce a warning. See `rendered.json` for the actual renderer versions and hashes. A source, coverage or reference output mismatch stops the build.

The [source manifest](assets/fonts/manifest.json) and [built-in font inventory](assets/fonts/lvgl-built-in-fonts.json) record versions, sources and licenses. Include the [Noto Sans SC](assets/fonts/OFL-NotoSansSC.txt), [Montserrat](assets/fonts/OFL-Montserrat-7.200.txt) and [Font Awesome](assets/fonts/OFL-FontAwesome-5.9.0.txt) notices and the [OFL 1.1 text](../../../product/assets/fonts/noto-sans-sc/OFL.txt) when distributing the fonts. Keep font originals, generated files and caches local.
