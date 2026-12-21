# SPDX-License-Identifier: MIT
# Private status bits and the expiry call below are specific to this component.
function(mqtt_verify dir)
    file(STRINGS "${dir}/idf_component.yml" version REGEX "^version: ")
    if(NOT version STREQUAL "version: 1.1.0")
        message(FATAL_ERROR "MQTT requires resolved espressif/mqtt 1.1.0")
    endif()
    if(NOT CMAKE_SCRIPT_MODE_FILE)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${dir}/idf_component.yml")
    endif()
    foreach(option PROTOCOL_5 USE_CUSTOM_CONFIG CUSTOM_OUTBOX DISABLE_API_LOCKS REPORT_DELETED_MESSAGES TASK_STACK_ON_EXTERNAL_MEMORY
                   SKIP_PUBLISH_IF_DISCONNECTED OUTBOX_DATA_ON_EXTERNAL_MEMORY)
        if(CONFIG_MQTT_${option})
            message(FATAL_ERROR "Unsupported CONFIG_MQTT_${option}")
        endif()
    endforeach()
    foreach(pair
        "mqtt_client.c=83e5a7065b8774dce83dd6b9be0163caed3a4fdbbd7de38b328e7e01911487dc"
        "lib/mqtt_outbox.c=5e17d0b15f699e241a89b28301d17507003813100e2f61cc4d0906362d51b5e3"
        "lib/include/mqtt_client_priv.h=dc613a10765ad9d68648065400fb2c52bb081cca1951c64f7e6b7df574971c49"
        "lib/include/mqtt_config.h=b16062e703223bfff86e9834825411352e24fd4f9c185bd6e1b75c7905253cc7"
        "lib/include/mqtt_outbox.h=12c5e19841bd0a21e9445d9ffe480103d206255c37272ce43c26d5428783c34f"
        "Kconfig=b80dcdfd895c1c0b93c40c10e1001963782c9ca41fd582f4bcdee3486c99b516")
        string(REPLACE "=" ";" parts "${pair}")
        list(GET parts 0 path)
        list(GET parts 1 expected)
        file(SHA256 "${dir}/${path}" actual)
        if(NOT actual STREQUAL expected)
            message(FATAL_ERROR "Unexpected MQTT source: ${path}")
        endif()
        if(NOT CMAKE_SCRIPT_MODE_FILE)
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${dir}/${path}")
        endif()
    endforeach()
endfunction()
