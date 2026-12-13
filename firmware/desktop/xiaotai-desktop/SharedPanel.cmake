# Match both ESP-IDF touch boards. An offline source checkout may be supplied
# with FETCHCONTENT_SOURCE_DIR_XIAOTAI_LVGL.
include(FetchContent)
FetchContent_Declare(xiaotai_lvgl
    URL https://codeload.github.com/lvgl/lvgl/tar.gz/refs/tags/v8.3.11
    URL_HASH SHA256=83b7325a4b78cbb19a39f3ac75346c8086926d7faeab5ff2d825c20da0bbdb46
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR unused)
FetchContent_MakeAvailable(xiaotai_lvgl)
file(GLOB_RECURSE lv_sources "${xiaotai_lvgl_SOURCE_DIR}/src/*.c")
include("${repo}/platforms/common/ProductFont.cmake")
set(board_file "${repo}/boards/tangeai/desktop/board.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${board_file}")
file(READ "${board_file}" board_data)
string(JSON display_layout GET "${board_data}" variants 0 layout_profile)
xiaotai_product_font("${repo}" "${display_layout}" font_size font_source)
if(NOT display_layout STREQUAL "compact")
    message(FATAL_ERROR "The 320x240 desktop panel requires the compact layout")
endif()
add_library(desktop_lvgl STATIC ${lv_sources} "${font_source}")
target_compile_definitions(desktop_lvgl PUBLIC XIAOTAI_PRODUCT_FONT_SIZE=${font_size})
target_include_directories(desktop_lvgl PUBLIC "${xiaotai_lvgl_SOURCE_DIR}")
target_compile_definitions(desktop_lvgl PUBLIC LV_CONF_SKIP=1 LV_MEM_CUSTOM=1 LV_COLOR_DEPTH=16 LV_FONT_FMT_TXT_LARGE=1 LV_USE_FONT_COMPRESSED=1)
target_include_directories(xiaotai-desktop PRIVATE "${repo}/platforms/common/include")
target_link_libraries(xiaotai-desktop PRIVATE desktop_lvgl)
install(FILES "${xiaotai_lvgl_SOURCE_DIR}/LICENCE.txt" DESTINATION licenses RENAME LVGL.txt)
target_compile_definitions(desktop_lvgl PUBLIC LV_FONT_MONTSERRAT_48=1)
install(FILES "${product}/assets/fonts/noto-sans-sc/OFL.txt" DESTINATION licenses RENAME NotoSansSC-OFL.txt)
install(FILES "${product}/assets/fonts/noto-sans-sc/NOTICE.txt" DESTINATION licenses RENAME NotoSansSC-NOTICE.txt)

add_executable(desktop_board_panel_test tests/test_panel_board.c)
target_include_directories(desktop_board_panel_test PRIVATE
    "${repo}/product/include"
    "${repo}/platforms/common/include"
    "${repo}/platforms/esp-idf/components/starter_product/src")
target_link_libraries(desktop_board_panel_test PRIVATE desktop_lvgl m)
