set(xiaotai_starter_runtime_dir "${CMAKE_CURRENT_LIST_DIR}")

idf_component_register(
    SRCS
        "${xiaotai_starter_runtime_dir}/src/starter_recognition.c"
        "${xiaotai_starter_runtime_dir}/../../../../product/src/xiaotai_recognition.c"
        "${xiaotai_starter_runtime_dir}/src/starter_runtime.c"
        "${xiaotai_starter_runtime_dir}/../../../../product/src/xiaotai_runtime.c"
        "${xiaotai_starter_runtime_dir}/../../../../product/src/xiaotai_ai_protocol.c"
        "${xiaotai_starter_runtime_dir}/../../../../product/src/xiaotai_ai_view.c"
    INCLUDE_DIRS
        "${xiaotai_starter_runtime_dir}/include"
        "${xiaotai_starter_runtime_dir}/../../../../product/include"
    REQUIRES espressif__cjson
    PRIV_REQUIRES
        starter_ota wifi_manager
        nvs_flash
        esp_timer
        esp_system
        freertos
        platform_client
        runtime_config
        starter_media
        starter_tirtc
)

if(CONFIG_STARTER_AQUARIUM)
    target_sources(${COMPONENT_LIB} PRIVATE
        "${xiaotai_starter_runtime_dir}/../../../../product/src/xiaotai_aquarium.c")
endif()

if(CONFIG_STARTER_AQUARIUM_LUA_ONLY)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_AQUARIUM_TRANSPORT_ONLY)
endif()

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    if(NOT XIAOTAI_BOARD_MODEL)
        message(FATAL_ERROR "Board configuration requires XIAOTAI_BOARD_MODEL")
    endif()
    target_compile_definitions(${COMPONENT_LIB} PRIVATE
        XIAOTAI_BOARD_MODEL="${XIAOTAI_BOARD_MODEL}" XIAOTAI_FIRMWARE_FAMILY="xiaotai")
    if(XIAOTAI_BOARD_MANIFEST)
        include("${XIAOTAI_REPO_ROOT}/platforms/esp-idf/cmake/xiaotai_board_spec.cmake")
        xiaotai_board_camera_codec("${XIAOTAI_BOARD_MANIFEST}" "${XIAOTAI_BOARD_VARIANT}" camera_codec)
        if(camera_codec AND NOT camera_codec STREQUAL "mjpeg")
            message(FATAL_ERROR "The S3 media adapter requires an MJPEG uplink")
        endif()
        target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_BOARD_CAMERA_CODEC="${camera_codec}")
    endif()
    idf_build_get_property(firmware_identity PROJECT_VER)
    string(REGEX REPLACE "[+].*$" "" product_version "${firmware_identity}")
    if(firmware_identity MATCHES "[+]build[.]([1-9][0-9]*)$")
        target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_PROFILE_BUILD_NUMBER=${CMAKE_MATCH_1})
    endif()
    target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_PROFILE_VERSION="${product_version}")
endif()
