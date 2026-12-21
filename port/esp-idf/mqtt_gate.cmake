# SPDX-License-Identifier: MIT
# Private status bits and the expiry call below are specific to this component.
function(mqtt_verify dir)
    file(STRINGS "${dir}/idf_component.yml" version REGEX "^version: ")
    if(NOT version STREQUAL "version: 1.1.0")
        message(FATAL_ERROR "MQTT requires resolved espressif/mqtt 1.1.0")
    endif()
    if(NOT CMAKE_SCRIPT_MODE_FILE)
        file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/mqtt_port.path" CONTENT "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/mqtt.c")
        file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/mqtt_component.path" CONTENT "${dir}")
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
        "CMakeLists.txt=c497a329f336f801af4f697e956db5de23721a89000696e7d354e3f35ba158b6"
        "lib/mqtt_outbox/CMakeLists.txt=32d7f919dce119a2238226c2676ed2ee19a44a6da72d259310c20a2874b71a85"
        "include/mqtt_client.h=da851009a71d3e381f7dd4973b84a0f0499f7090a8aaf215572ad7aaba60e179"
        "lib/mqtt_msg.c=4f030f744316677de0d852968b5c6e8d99dfa9f3e8601c6800385779c05096cc"
        "lib/mqtt_outbox.c=5e17d0b15f699e241a89b28301d17507003813100e2f61cc4d0906362d51b5e3"
        "lib/include/mqtt_client_priv.h=dc613a10765ad9d68648065400fb2c52bb081cca1951c64f7e6b7df574971c49"
        "lib/include/mqtt_config.h=b16062e703223bfff86e9834825411352e24fd4f9c185bd6e1b75c7905253cc7"
        "lib/include/mqtt_outbox.h=12c5e19841bd0a21e9445d9ffe480103d206255c37272ce43c26d5428783c34f"
        "include/mqtt_supported_features.h=4f9a6d7ac6e01517722861a16276df8dfef9791339e35c169a57691b909a85f8"
        "lib/include/mqtt_msg.h=c3dbd6b37f168662c995406af2f4119fe2cb869a376667cf11949b9fc3089009"
        "lib/include/platform.h=95fe9b4feb2c78977a3506b6772997b64e58a173897d370d61ba0468a91b8d45"
        "lib/include/platform_esp32_idf.h=c7b3dde6f103bb0af86a653b0e263d57011b85d44e1264e69df7731a7631e80a"
        "lib/platform_esp32_idf.c=cd94d14de26dddc0498683cb512e41e86bfa9d227e899de7d84aeadce95d4d28"
        "lib/mqtt_utils/CMakeLists.txt=3f78ae03420c5cfc1a63cb89a6682531d0cda38a69b004132f3e0f93c7dad12b"
        "lib/mqtt_utils/mqtt_utils.c=b59a589d9ce4aab80445eabc40ee070439834c26ae0f51151477b1af1794d3d7"
        "lib/mqtt_utils/include/mqtt_utils.h=9b49beb2592e31c206c337a33802c195d1957305da20916d5c4999a9492b3cba"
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

# IDF creates the application ELF after registering components. Attach this
# check in its defining directory, before any dependent image can be packed.
function(mqtt_check_elf)
    set(elf "${CMAKE_PROJECT_NAME}.elf")
    set(check "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/mqtt_link.py")
    idf_build_get_property(python PYTHON)
    set_property(TARGET "${elf}" APPEND PROPERTY LINK_DEPENDS "${check}")
    add_custom_command(TARGET "${elf}" POST_BUILD
        COMMAND "${python}" "${check}" "${CMAKE_BINARY_DIR}/${CMAKE_PROJECT_NAME}.map"
        VERBATIM)
endfunction()
