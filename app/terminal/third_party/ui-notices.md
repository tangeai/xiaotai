# UI sources and notices

The Linux 720×720 UI is an independent application implementation. Its visual
palette, terminology and page/state vocabulary follow these XiaoTai references:

- tangeai/xiaotai-lierda, commit `a860a2857d405b297843c77ec6acda5a6c9049c1`,
  `examples/NT26FxDx_OpenKit/tirtc_pro/ui/` (application UI: MIT).
  <https://github.com/tangeai/xiaotai-lierda/tree/a860a2857d405b297843c77ec6acda5a6c9049c1/examples/NT26FxDx_OpenKit/tirtc_pro/ui>
- tangeai/xiaotai-esp32, commit `26a1ebed0f597ed4f7eb6b1c41c157ba918e985b`,
  `waveshare-esp32p4-xiaotai/components/starter_product/src/` (application: MIT).
  <https://github.com/tangeai/xiaotai-esp32/tree/26a1ebed0f597ed4f7eb6b1c41c157ba918e985b/waveshare-esp32p4-xiaotai/components/starter_product/src>

No upstream phone image, QR code, ringtone, mixed-source Chinese font, RTOS
adapter or SDK binary is copied into this UI. The procedural expression engine
is adapted from the MIT-licensed XiaoTai UI at the fixed revision recorded in
`xiaotai-face-source.json`; `xiaotai-face-MIT.txt` retains its license notice.
The Linux port uses a bounded transparent BGRA canvas and preserves the
original pose/motion definitions. Project/product names retain their respective
ownership. The upstream application MIT texts are retained beside this notice.

Noto Sans SC comes from google/fonts at commit
`2894aab31764f10f29c421bdfd2340d3b382d384`, under SIL Open Font License 1.1.
The source URL, checksum and OFL text are in `app/terminal/assets/fonts/`.
The original RV1106 font builder produced the four base LVGL subsets.
The 28 px caption supplement uses additional glyphs from the same source
at weight 400 and 2 bits per pixel. Existing glyphs retain their original
bitmaps. The application uses `app/terminal/tools/assets.py` to verify and
unpack the generated C sources. The device does not need the source TTF.
Generated C bitmaps remain covered by the font's OFL terms.

To reproduce the caption supplement, use the source file identified by
`source_url` and `source_sha256` in [manifest.json](../assets/fonts/manifest.json).
Run from the repository root with Python 3.12, Pillow 10.2.0 and FreeType 2.13.2.
The generator verifies the input digest before loading the font.

```bash
python3 app/terminal/tools/caption_font.py --source /path/to/NotoSansSC-wght.ttf --out build/caption-font
cmp build/caption-font/generated.json app/terminal/assets/fonts/generated.json
```

LVGL code uses its MIT license. The enabled LVGL built-in fonts (14/24/48 px)
also contain Montserrat Medium 7.200 and Font Awesome 5.9.0 glyphs, which use
SIL OFL 1.1 rather than the LVGL code license. Their versions and copyright
notices were read directly from the exact LVGL commit's TTF/WOFF name tables.
`app/terminal/assets/fonts/lvgl-built-in-fonts.json` records those source binary hashes,
official license URLs and bundled notice hashes. The matching Montserrat
7.200 OFL is retained verbatim. Font Awesome's 5.9.0 license notice and original
embedded copyright are retained, together with the full unchanged OFL 1.1
license body from its official 6.1.0 notice (the font remains version 5.9.0).
The runtime package includes all three font notices and both font provenance
manifests; source TTF/WOFF files are not installed on the board.

Runtime uses LVGL 8.3.11; UI rendering and event dispatch have exactly one
owner thread. Unused built-in fonts are disabled in the LVGL configuration.
The font-license statements above cover the fonts linked into this runtime,
not every unused font table inherited in the upstream LVGL source checkout.
Those unused tables are not part of this runtime distribution; a separate
complete-source redistribution would require its own asset review.
