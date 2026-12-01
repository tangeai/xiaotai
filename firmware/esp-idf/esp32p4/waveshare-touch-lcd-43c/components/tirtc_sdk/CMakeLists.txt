# Keep vendor files outside the component so SDK replacement preserves project gates.
set(board_ir "${CMAKE_CURRENT_LIST_DIR}/../../hardware-ir.json")
file(READ "${board_ir}" board_metadata)
string(JSON sdk_path GET "${board_metadata}" toolchain tirtc sdk_path)
string(JSON sdk_sha256 GET "${board_metadata}" toolchain tirtc archive_sha256)
get_filename_component(TIRTC_SDK_DIR "${CMAKE_CURRENT_LIST_DIR}/../../${sdk_path}" ABSOLUTE)
foreach(required IN ITEMS include/tirtc/tiRTC.h lib/libTiRTC.a manifest/build-contract.env)
    if(NOT EXISTS "${TIRTC_SDK_DIR}/${required}")
        message(FATAL_ERROR "Incomplete TiRTC P4 SDK: ${TIRTC_SDK_DIR}/${required}")
    endif()
endforeach()

idf_component_register(
    SRCS "src/tirtc_task_stack_policy.c"
    WHOLE_ARCHIVE
    INCLUDE_DIRS "${TIRTC_SDK_DIR}/include" "${TIRTC_SDK_DIR}/include/tirtc"
    REQUIRES freertos esp_http_client esp_netif esp_timer hal heap vfs pthread esp_libc espressif__cjson lwip mbedtls soc
)

if(CMAKE_BUILD_EARLY_EXPANSION)
    return()
endif()

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${board_ir}" "${TIRTC_SDK_DIR}/lib/libTiRTC.a")
get_filename_component(sdk_profile "${TIRTC_SDK_DIR}" NAME)
if(CONFIG_ESP32P4_SELECTS_REV_LESS_V3)
    set(expected_profile "rev-lt3-idf6.1.1")
else()
    set(expected_profile "rev-ge3-idf6.1.1")
endif()
if(NOT sdk_profile STREQUAL expected_profile)
    message(FATAL_ERROR "TiRTC SDK ${sdk_profile} does not match the configured P4 silicon revision")
endif()
if(NOT CONFIG_ESP32P4_SELECTS_REV_LESS_V3 AND
   (NOT DEFINED CONFIG_ESP32P4_REV_MIN_FULL OR CONFIG_ESP32P4_REV_MIN_FULL LESS 301))
    message(FATAL_ERROR "The rev-ge3 TiRTC SDK requires a minimum P4 silicon revision of 3.1")
endif()
set(TIRTC_LIB "${TIRTC_SDK_DIR}/lib/libTiRTC.a")

if(NOT EXISTS "${TIRTC_LIB}")
    message(FATAL_ERROR "TiRTC static library not found: ${TIRTC_LIB}")
endif()

# The supplied TiRTC 2.6.3 P4 archive is not interchangeable with the S3 SDK.
if(NOT IDF_TARGET STREQUAL "esp32p4")
    message(FATAL_ERROR "XiaoTai P4 requires the ESP32-P4 target")
endif()
if(NOT IDF_VERSION_MAJOR EQUAL 6 OR NOT IDF_VERSION_MINOR EQUAL 1 OR
   NOT IDF_VERSION_PATCH EQUAL 1)
    message(FATAL_ERROR "The pinned TiRTC P4 baseline requires ESP-IDF 6.1.1")
endif()
if(NOT CONFIG_LIBC_NEWLIB)
    message(FATAL_ERROR "TiRTC P4 requires Newlib")
endif()
if(NOT CONFIG_FREERTOS_HZ EQUAL 1000 OR
   CONFIG_FREERTOS_USE_TRACE_FACILITY OR CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS OR
   CONFIG_FREERTOS_USE_STATS_FORMATTING_FUNCTIONS)
    message(FATAL_ERROR "TiRTC P4 requires 1000 Hz ticks and disabled trace/runtime stats")
endif()
file(SHA256 "${TIRTC_LIB}" TIRTC_LIB_SHA256)
if(NOT CONFIG_MBEDTLS_CERTIFICATE_BUNDLE OR NOT CONFIG_LWIP_MAX_SOCKETS EQUAL 10)
    message(FATAL_ERROR "P4 SDK requires the certificate bundle and 10 application sockets")
endif()
if(NOT TIRTC_LIB_SHA256 STREQUAL sdk_sha256)
    message(FATAL_ERROR "TiRTC archive differs from the pinned P4 baseline; review its ABI before updating the contract")
endif()

add_library(tirtc_single_prebuilt STATIC IMPORTED)
file(STRINGS "${TIRTC_SDK_DIR}/manifest/build-contract.env"
    TIRTC_SEMAPHORE_CONTRACT REGEX "^STATIC_SEMAPHORE_T_SIZE=[0-9]+$")
if(NOT TIRTC_SEMAPHORE_CONTRACT STREQUAL "STATIC_SEMAPHORE_T_SIZE=84")
    message(FATAL_ERROR "Pinned P4 archive requires an 84-byte StaticSemaphore_t (see manifest/build-contract.env)")
endif()
target_compile_definitions(${COMPONENT_LIB} INTERFACE TIRTC_SDK_STATIC_SEMAPHORE_SIZE=84)
set_target_properties(tirtc_single_prebuilt PROPERTIES IMPORTED_LOCATION "${TIRTC_LIB}")

# libwebrtc_nosctp.a is bundled into libTiRTC.a; the app links this SDK archive only.
add_library(tirtc_link_bundle INTERFACE)
target_link_libraries(tirtc_link_bundle INTERFACE
    "-Wl,--start-group"
    "-Wl,--whole-archive" tirtc_single_prebuilt "-Wl,--no-whole-archive"
    $<TARGET_FILE:__idf_freertos>
    $<TARGET_FILE:__idf_esp_timer>
    $<TARGET_FILE:__idf_heap>
    $<TARGET_FILE:__idf_vfs>
    $<TARGET_FILE:__idf_pthread>
    $<TARGET_FILE:__idf_esp_libc>
    $<TARGET_FILE:__idf_esp_netif>
    $<TARGET_FILE:__idf_lwip>
    $<TARGET_FILE:__idf_mbedtls>
    $<TARGET_FILE:__idf_hal>
    $<TARGET_FILE:__idf_soc>
    "-Wl,--end-group")

target_link_libraries(${COMPONENT_LIB} INTERFACE tirtc_link_bundle)

# Preserve SDK ABI while raising only the rtc_thread minimum stack budget.
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=freertos_ThreadCreateWithStackSize")
