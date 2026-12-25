# SPDX-License-Identifier: MIT
# L4 driver of a Wi-Fi coprocessor reached through ESP-Hosted: the network part
# (xiaotai_network_t, kind XIAOTAI_NETWORK_WIFI_COPROCESSOR) with the link
# bring-up and the coprocessor's identity. Plain C header in include/, the
# implementation in esp-idf/. Registered as the IDF component xiaotai_hal_hosted
# by firmware/esp-idf/xiaotai_components.cmake; its own component because only
# boards with such a coprocessor pull in ESP-Hosted. ESP-Hosted comes from
# Espressif's component registry (espressif/esp_hosted 3.0.7, pinned by the
# firmware project); the build applies the 2.x-verified patches in
# esp-idf/patches to a copy of the affected sources (esp-idf/hosted_overlay.cmake),
# so the managed tree stays pristine. The transport (bus, pins, reset line) is
# the firmware project's ESP-Hosted configuration.
if(ESP_PLATFORM)
    set(dir "${CMAKE_CURRENT_LIST_DIR}")
    idf_component_register(
        SRCS "${dir}/esp-idf/coprocessor_hosted.c"
        INCLUDE_DIRS "${dir}/include"
        REQUIRES xiaotai_hal xiaotai_port
        PRIV_REQUIRES espressif__esp_hosted esp_event esp_wifi)
    if(DEFINED XIAOTAI_COPROCESSOR_PROTOCOL_VERSION AND NOT XIAOTAI_COPROCESSOR_PROTOCOL_VERSION STREQUAL "")
        target_compile_definitions(${COMPONENT_LIB} PRIVATE
            "XIAOTAI_COPROCESSOR_PROTOCOL_VERSION=\"${XIAOTAI_COPROCESSOR_PROTOCOL_VERSION}\"")
    endif()
    include("${dir}/esp-idf/hosted_overlay.cmake")
    # Target properties can be edited only after all ESP-Hosted targets exist.
    if(CONFIG_ESP_HOSTED_HOST_TRANSPORT_BUS_SDIO)
        cmake_language(DEFER DIRECTORY "${PROJECT_SOURCE_DIR}" CALL xiaotai_coprocessor_hosted_overlay TRUE)
    else()
        cmake_language(DEFER DIRECTORY "${PROJECT_SOURCE_DIR}" CALL xiaotai_coprocessor_hosted_overlay FALSE)
    endif()
    return()
endif()
