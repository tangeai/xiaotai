# SPDX-License-Identifier: MIT
set(_xt_embed_args)
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    set(_xt_c6_bin "${XIAOTAI_C6_SLAVE_BIN}")
    if(NOT _xt_c6_bin AND DEFINED ENV{XIAOTAI_C6_SLAVE_BIN})
        set(_xt_c6_bin "$ENV{XIAOTAI_C6_SLAVE_BIN}")
    endif()
    if(NOT _xt_c6_bin OR NOT EXISTS "${_xt_c6_bin}")
        message(FATAL_ERROR
            "XIAOTAI_C6_SLAVE_BIN must point to the built ESP32-C6 3.0.7 slave binary. "
            "Run tools/firmware/build_c6_updater.py to build both slave and updater.")
    endif()

    set(_xt_embedded_bin "${CMAKE_BINARY_DIR}/embedded/c6_slave.bin")
    configure_file("${_xt_c6_bin}" "${_xt_embedded_bin}" COPYONLY)
    set(_xt_embed_args EMBED_FILES "${_xt_embedded_bin}")
endif()

idf_component_register(
    SRCS "upgrade.c" "upgrade_fsm.c"
    INCLUDE_DIRS "."
    ${_xt_embed_args}
    REQUIRES esp_hosted app_update nvs_flash esp_netif esp_event
)
