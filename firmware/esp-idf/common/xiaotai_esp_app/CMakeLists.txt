# SPDX-License-Identifier: MIT
# Source-less ESP-IDF aggregator component for the 3.0 shared live entry
# (include/xiaotai/esp_app.h). Exactly one component supplies the entry.
if(NOT ESP_PLATFORM)
    return()
endif()
idf_build_get_property(project_dir PROJECT_DIR)
include("${project_dir}/generated/xiaotai_3_0.cmake")
set(tirtc)
if(XIAOTAI_TIRTC_DIR OR NOT "$ENV{XIAOTAI_TIRTC_DIR}" STREQUAL "")
    set(tirtc xiaotai_rtc_tirtc)
endif()
set(adapters)
if(XIAOTAI_APP_H264 OR XIAOTAI_APP_MJPEG)
    list(APPEND adapters xiaotai_hal_camera)
endif()
# Keep xiaotai_identity, xiaotai_media, and xiaotai_desk before xiaotai_cloud so
# core/cloud/CMakeLists.txt sees their idf:: targets and creates xiaotai_live_start.
idf_component_register(
    INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
    REQUIRES xiaotai_port xiaotai_framework xiaotai_hal xiaotai_hal_drivers
             xiaotai_identity xiaotai_media xiaotai_desk xiaotai_api xiaotai_cloud
             xiaotai_net xiaotai_status_panel xiaotai_desk_console
             ${tirtc} ${adapters})
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    if(NOT TARGET xiaotai_live_start)
        message(FATAL_ERROR "xiaotai_esp_app: xiaotai_live_start target missing (check xiaotai_cloud evaluation order)")
    endif()
    if(CONFIG_XIAOTAI_COMPANION_START)
        target_compile_definitions(xiaotai_live_start PRIVATE XIAOTAI_CUSTOM_LIVE_ENTRY=1)
        target_link_libraries(${COMPONENT_LIB} INTERFACE idf::xiaotai_companion_ui)
    endif()
    set(live_link_deps
        idf::xiaotai_hal
        idf::xiaotai_net
        idf::xiaotai_status_panel
        idf::xiaotai_desk_console)
    if(TARGET idf::xiaotai_hal_camera)
        list(APPEND live_link_deps idf::xiaotai_hal_camera)
        idf_component_add_link_dependency(FROM xiaotai_hal TO xiaotai_hal_camera)
    endif()
    target_link_libraries(xiaotai_live_start INTERFACE ${live_link_deps})
    target_link_libraries(${COMPONENT_LIB} INTERFACE xiaotai_live_start)
endif()
