# UI sources and notices

The companion large-display layout uses the shared UI actions and LVGL 9.
Its visual palette, terminology and page vocabulary follow these references:

- tangeai/xiaotai-lierda, commit `a860a2857d405b297843c77ec6acda5a6c9049c1`,
  `examples/NT26FxDx_OpenKit/tirtc_pro/ui/` (application UI: MIT).
  <https://github.com/tangeai/xiaotai-lierda/tree/a860a2857d405b297843c77ec6acda5a6c9049c1/examples/NT26FxDx_OpenKit/tirtc_pro/ui>
- tangeai/xiaotai-esp32, commit `26a1ebed0f597ed4f7eb6b1c41c157ba918e985b`,
  `waveshare-esp32p4-xiaotai/components/starter_product/src/` (application: MIT).
  <https://github.com/tangeai/xiaotai-esp32/tree/26a1ebed0f597ed4f7eb6b1c41c157ba918e985b/waveshare-esp32p4-xiaotai/components/starter_product/src>

The QR code comes from the shared product assets.
The layout uses no external
phone image, ringtone, mixed-source font, RTOS adapter or SDK binary. The procedural expression engine
is adapted from the MIT-licensed XiaoTai UI at the fixed revision recorded in
`xiaotai-face-source.json`. The UI subdirectory has its own
[MIT license](https://github.com/tangeai/xiaotai-lierda/blob/a860a2857d405b297843c77ec6acda5a6c9049c1/examples/NT26FxDx_OpenKit/tirtc_pro/ui/LICENSE),
which matches the repository LICENSE.
The Linux port uses a bounded transparent BGRA canvas and preserves the
original pose/motion definitions. Project/product names retain their respective
ownership. The installer retains the MIT notice in `licenses/xiaotai-LICENSE`
and this file in `licenses/ui-notices.md`.

Noto Sans SC comes from google/fonts at commit
`2894aab31764f10f29c421bdfd2340d3b382d384`, under SIL Open Font License 1.1.
The source URL, checksum and OFL text are in `app/companion_ui/large/assets/fonts/`.
The license entries in the sha256 maps identify the original downloads.
The repository_sha256 maps cover the checked-in copies with LF endings,
with one trailing space removed on line 21 of the Noto and Montserrat licenses.
The terminal build generates the four LVGL font subsets and the 28 px
caption supplement locally. It checks the source digest before loading
the TTF and verifies all five generated C files against `generated.json`.
The supplement adds 2-bit glyphs at weight 400. Existing 4-bit glyphs keep
their original bitmaps. The generated sources remain under the OFL.
To reproduce these hashes use Ubuntu 24.04, Python 3.12, Pillow 10.2.0
with FreeType 2.13.2 and RAQM 0.10.1. Other rasterizers may produce
different hashes. The build records the actual versions and output
hashes in `rendered.json`. The device does not need the source TTF.

LVGL code uses its MIT license. The enabled LVGL built-in fonts (14/24/48 px)
also contain Montserrat Medium 7.200 and Font Awesome 5.9.0 glyphs, which use
the SIL OFL 1.1. See `lvgl-built-in-fonts.json` for exact source versions,
copyright notices, file hashes and upstream license links. The original
Font Awesome 5.9.0 license notice is retained in full. The embedded
copyright is "Copyright (c) Font Awesome". The installer also includes
the SIL OFL 1.1 terms from `product/assets/fonts/noto-sans-sc/OFL.txt`.
Source TTF and WOFF files are not installed on the board.

Runtime uses LVGL 9.5.0; UI rendering and event dispatch have exactly one
owner thread. Unused built-in fonts are disabled in the LVGL configuration.
The font-license statements above cover the fonts linked into this runtime,
not every unused font table inherited in the upstream LVGL source checkout.
Those unused tables are not part of this runtime distribution; a separate
complete-source redistribution would require its own asset review.
