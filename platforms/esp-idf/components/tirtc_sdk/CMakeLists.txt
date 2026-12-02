# 这个 CMake 模块只负责校验和链接预编译 TiRTC SDK，不承载业务代码。
if(NOT DEFINED TIRTC_SDK_DIR OR TIRTC_SDK_DIR STREQUAL "")
    if(DEFINED ENV{TIRTC_SDK_DIR} AND NOT "$ENV{TIRTC_SDK_DIR}" STREQUAL "")
        set(TIRTC_SDK_DIR "$ENV{TIRTC_SDK_DIR}")
    else()
        get_filename_component(TIRTC_SDK_DIR
            "${CMAKE_CURRENT_LIST_DIR}/../../third_party/tirtc/esp32s3" ABSOLUTE)
    endif()
endif()

set(TIRTC_HEADER "${TIRTC_SDK_DIR}/include/tirtc/tiRTC.h")
set(TIRTC_LIBRARY "${TIRTC_SDK_DIR}/lib/libTiRTC.a")
set(TIRTC_CONTRACT "${TIRTC_SDK_DIR}/manifest/build-contract.env")

foreach(required_file IN ITEMS "${TIRTC_HEADER}" "${TIRTC_LIBRARY}" "${TIRTC_CONTRACT}")
    if(NOT EXISTS "${required_file}")
        message(FATAL_ERROR "Incomplete TiRTC ESP32 SDK, missing: ${required_file}")
    endif()
endforeach()

idf_component_register(
    SRCS "src/tirtc_task_stack_policy.c"
    INCLUDE_DIRS "${TIRTC_SDK_DIR}/include"
    REQUIRES freertos esp_http_client esp_netif esp_timer hal espressif__cjson lwip mbedtls soc
    # Keep the linker wrapper even though no application object references it
    # directly; TiRTC's prebuilt archive is the sole caller after --wrap.
    WHOLE_ARCHIVE
)

if(CMAKE_BUILD_EARLY_EXPANSION)
    return()
endif()

function(tirtc_read_contract contract_key output_variable)
    file(STRINGS "${TIRTC_CONTRACT}" contract_line REGEX "^${contract_key}=")
    if(contract_line STREQUAL "")
        message(FATAL_ERROR "TiRTC build contract is missing ${contract_key}")
    endif()
    string(REGEX REPLACE "^[^=]+=" "" contract_value "${contract_line}")
    set(${output_variable} "${contract_value}" PARENT_SCOPE)
endfunction()

tirtc_read_contract("FREERTOS_HZ" TIRTC_CONTRACT_FREERTOS_HZ)
if(NOT IDF_TARGET STREQUAL "esp32s3" OR
   NOT "${CONFIG_FREERTOS_HZ}" STREQUAL "${TIRTC_CONTRACT_FREERTOS_HZ}" OR
   CONFIG_FREERTOS_USE_TRACE_FACILITY OR CONFIG_FREERTOS_USE_STATS_FORMATTING_FUNCTIONS OR
   CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS OR NOT CONFIG_LIBC_PICOLIBC OR
   NOT CONFIG_LIBC_PICOLIBC_NEWLIB_COMPATIBILITY OR NOT CONFIG_SPIRAM_USE_MALLOC OR
   NOT CONFIG_STDATOMIC_S32C1I_SPIRAM_WORKAROUND)
    message(FATAL_ERROR "TiRTC S3 requires its documented FreeRTOS, Picolibc and PSRAM ABI")
endif()

target_compile_definitions(${COMPONENT_LIB} INTERFACE TIRTC_SDK_STATIC_SEMAPHORE_SIZE=84)

add_library(tirtc_esp32s3_prebuilt STATIC IMPORTED GLOBAL)
set_target_properties(tirtc_esp32s3_prebuilt PROPERTIES
    IMPORTED_LOCATION "${TIRTC_LIBRARY}"
)

# start-group/end-group 解决预编译 SDK 与 ESP-IDF 静态库之间的循环符号依赖。
add_library(tirtc_esp32s3_link_bundle INTERFACE)
target_link_libraries(tirtc_esp32s3_link_bundle INTERFACE
    "-Wl,--start-group"
    "-Wl,--whole-archive" tirtc_esp32s3_prebuilt "-Wl,--no-whole-archive"
    $<TARGET_FILE:__idf_lwip>
    $<TARGET_FILE:__idf_mbedtls>
    $<TARGET_FILE:__idf_hal>
    $<TARGET_FILE:__idf_soc>
    "-Wl,--end-group"
)
target_link_libraries(${COMPONENT_LIB} INTERFACE tirtc_esp32s3_link_bundle)

# Keep the SDK task-stack compatibility boundary local to this component.
# This is deliberately a linker wrapper rather than a binary archive patch:
# it survives SDK library layout changes and covers every TiRTC call site.
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=freertos_ThreadCreateWithStackSize"
)
