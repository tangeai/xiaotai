include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/xiaotai_repository.cmake")
xiaotai_find_repository_root(XIAOTAI_REPO_ROOT)
set(board_dir "${XIAOTAI_REPO_ROOT}/boards/custom/esp32s3-phone")
set(media_s3_dir "${XIAOTAI_REPO_ROOT}/platforms/esp-idf/components/starter_media_s3")
include("${XIAOTAI_REPO_ROOT}/platforms/esp-idf/components/starter_media_common/CMakeLists.txt")

# 直接引用平台源码:原工程的 src/ 下是 Windows 下退化为纯文本的
# git 符号链接,拷贝到其它机器会编译失败。
idf_component_register(
    SRCS
        ${XIAOTAI_STARTER_MEDIA_COMMON_SRCS}
        "${media_s3_dir}/starter_jpeg_collector.c"
        "${media_s3_dir}/starter_media.c"
        "${board_dir}/board_adapter.c"
    INCLUDE_DIRS "include" "${XIAOTAI_STARTER_MEDIA_COMMON_INCLUDE_DIR}"
    PRIV_INCLUDE_DIRS
        "${board_dir}"
        "${media_s3_dir}"
        "${XIAOTAI_REPO_ROOT}/platforms/common/include"
    REQUIRES starter_tirtc starter_voice esp_driver_i2c
    PRIV_REQUIRES
        esp_driver_spi
        esp_driver_gpio
        esp_driver_i2s
        esp_timer
        freertos
        log
        esp_codec_dev
        esp32-camera
        esp_audio_codec
        esp-sr
)

target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_S3_RAW_RECOGNITION=1)
