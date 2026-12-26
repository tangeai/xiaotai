# SPDX-License-Identifier: MIT
# Linux assembly and the optional large-panel replay use the same LVGL
# configuration, allocator, glyphs and QR image. Keep the host's default
# renderer and the embedded themes isolated from this 32-bit configuration.
file(GLOB_RECURSE lv_src CONFIGURE_DEPENDS "${LVGL}/src/*.c")
add_library(xt_lvgl STATIC ${lv_src} "${UI}/src/ui_memory.c")
target_include_directories(xt_lvgl PUBLIC "${LVGL}" "${UI}/config" "${XT_ROOT}/app/companion_ui/src")
target_compile_definitions(xt_lvgl PUBLIC LV_CONF_INCLUDE_SIMPLE)
set(font_dir "${CMAKE_CURRENT_BINARY_DIR}/fonts")
set(font_sources)
foreach(size 24 28 36 clock_112 caption_28)
    list(APPEND font_sources "${font_dir}/ui_font_${size}.c")
endforeach()
add_custom_command(OUTPUT ${font_sources} "${font_dir}/wechat_qr.h"
    COMMAND "${Python3_EXECUTABLE}" "${UI}/tools/assets.py" "${font_dir}"
    DEPENDS "${UI}/tools/assets.py" "${UI}/tools/caption_font.py" "${UI}/assets/characters.txt"
            "${XT_ROOT}/app/ui_themes/lcd_kit/assets/lcd_assets.json" "${UI}/assets/fonts/manifest.json" "${UI}/assets/fonts/generated.json" "${XT_ROOT}/product/assets/qr/wx_xiaotai.png"
    VERBATIM)
add_library(xt_fonts STATIC ${font_sources} "${font_dir}/wechat_qr.h")
target_include_directories(xt_fonts PRIVATE "${UI}/src")
target_link_libraries(xt_fonts PUBLIC xt_lvgl)
