# SPDX-License-Identifier: MIT
# L5 port: public headers in include/, shared logic in common/, one directory per
# system backend: host/ (tests), win32/ (Windows sample), esp-idf/ (every ESP
# chip). Paths are absolute so a firmware project can register this directory
# as the IDF component "xiaotai_port" from a wrapper (firmware/esp-idf/xiaotai_components.cmake).
if(ESP_PLATFORM)
    set(dir "${CMAKE_CURRENT_LIST_DIR}")
    if(COMPONENT_NAME STREQUAL "xiaotai_pcm_backend")
        # IDF discovers dependencies before sdkconfig exists. Keep the I2S
        # edge explicit even when no external codec component is selected.
        if(NOT CMAKE_BUILD_EARLY_EXPANSION AND NOT CONFIG_SOC_I2S_SUPPORTED)
            idf_component_register()
            return()
        endif()
        include("${dir}/esp-idf/pcm.cmake")
        idf_component_register(SRCS ${pcm_sources}
            PRIV_REQUIRES esp_driver_i2s esp_hal_i2s freertos esp_hw_support log)
        xiaotai_attach_pcm_stream(${COMPONENT_LIB})
        idf_build_get_property(build_components BUILD_COMPONENTS)
        if("espressif__esp_codec_dev" IN_LIST build_components)
            idf_component_optional_requires(PRIVATE espressif__esp_codec_dev)
            target_compile_definitions(${COMPONENT_LIB} PRIVATE PCM_CODEC_DEV=1)
        endif()
        return()
    endif()
    if(COMPONENT_NAME STREQUAL "xiaotai_dvp_backend")
        # Keep native camera includes and flags off mqtt.c and all HAL consumers.
        idf_component_register(
            SRCS "${dir}/esp-idf/camera_idf.c" "${dir}/esp-idf/camera_dvp.c" "${dir}/common/camera_dvp.c"
            PRIV_INCLUDE_DIRS "${dir}/include" "${dir}/common" "${dir}/esp-idf/include" "${PROJECT_DIR}/generated"
            PRIV_REQUIRES espressif__esp32-camera soc)
        if(CONFIG_CAMERA_PSRAM_DMA OR CONFIG_SCCB_HARDWARE_I2C_DRIVER_LEGACY)
            message(FATAL_ERROR "DVP requires internal DMA staging and the shared I2C master")
        endif()
        target_compile_definitions(${COMPONENT_LIB} PRIVATE BUS_CAMERA_DVP=1 BUS_DVP_CAPTURE=1)
        return()
    endif()
    if(COMPONENT_NAME STREQUAL "xiaotai_i2c_backend")
        idf_component_register(
            SRCS "${dir}/esp-idf/i2c_native.c"
            PRIV_INCLUDE_DIRS "${dir}/include" "${dir}/common" "${dir}/esp-idf/include"
            PRIV_REQUIRES esp_driver_i2c esp_driver_gpio freertos)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE BUS_I2C_SHARED=1)
        idf_build_get_property(build_components BUILD_COMPONENTS)
        if(IDF_TARGET STREQUAL "esp32s3" AND "xiaotai_dvp_backend" IN_LIST build_components)
            target_compile_definitions(${COMPONENT_LIB} PRIVATE BUS_DVP_CAPTURE=1)
        elseif(IDF_TARGET STREQUAL "esp32p4" AND "espressif__esp_video" IN_LIST build_components)
            target_compile_definitions(${COMPONENT_LIB} PRIVATE BUS_CAMERA_CSI=1 BUS_CSI_QUEUE=1)
        endif()
        return()
    endif()
    if(COMPONENT_NAME STREQUAL "xiaotai_panel_backend")
        # A private IDF static library. No exported include directory, definitions
        # or native compile options on the port (in particular mqtt.c) or HAL.
        idf_component_register(
            SRCS "${dir}/esp-idf/panel_idf.c"
            PRIV_INCLUDE_DIRS "${dir}/include" "${dir}/common" "${dir}/esp-idf/include"
            PRIV_REQUIRES esp_lcd esp_driver_gpio esp_driver_spi esp_hw_support esp_timer)
        if(CONFIG_SOC_MIPI_DSI_SUPPORTED)
            target_sources(${COMPONENT_LIB} PRIVATE "${dir}/esp-idf/dsi_idf.c")
        endif()
        idf_build_get_property(build_components BUILD_COMPONENTS)
        foreach(profile co5300 st7796)
            if("espressif__esp_lcd_${profile}" IN_LIST build_components)
                idf_component_optional_requires(PRIVATE "espressif__esp_lcd_${profile}")
                string(TOUPPER "${profile}" flag)
                target_compile_definitions(${COMPONENT_LIB} PRIVATE "PANEL_${flag}=1")
            endif()
        endforeach()
        return()
    endif()
    # HTTP is esp-idf/http.c on the platform's blocking esp_http_client (the network
    # engine downloads coprocessor images with it). MQTT is esp-idf/mqtt.c on the
    # stock esp-mqtt client, built only when the project locks espressif/mqtt (its
    # main component's idf_component.yml); without it xiaotai/port/mqtt.h has no
    # implementation and nothing may call it. The USB monitor stays in the 2.x SDK.
    set(native_mqtt)
    if(NOT CMAKE_BUILD_EARLY_EXPANSION)
        idf_build_get_property(build_components BUILD_COMPONENTS)
        if("espressif__mqtt" IN_LIST build_components)
            set(native_mqtt "${dir}/esp-idf/mqtt.c" "${dir}/common/mqtt_config.c"
                            "${dir}/common/mqtt_stop.c")
        endif()
    endif()
    set(cache_priv_requires)
    if(IDF_TARGET MATCHES "^(esp32s3|esp32s31|esp32p4)$")
        set(cache_priv_requires esp_mm esp_psram)
    endif()
    # Keep i2c_shared.c after its consumer chip.c in the archive. A second
    # extraction pass places it between the Xtensa MQTT wrapper and outbox,
    # turning the direct call verified by mqtt_link.py into a long call.
    idf_component_register(
        SRCS "${dir}/common/panel.c" "${dir}/common/bus.c" "${dir}/common/chip.c"
             "${dir}/common/i2c_shared.c" "${dir}/esp-idf/bus_idf.c" "${dir}/esp-idf/pins_idf.c"
             "${dir}/esp-idf/os.c" "${dir}/esp-idf/mem.c" "${dir}/esp-idf/sys.c" "${dir}/esp-idf/diag.c"
             "${dir}/esp-idf/kv_nvs.c" "${dir}/esp-idf/kv_ro_idf.c" "${dir}/esp-idf/digest.c" "${dir}/esp-idf/clock.c"
             "${dir}/esp-idf/mem_diag.c" "${dir}/esp-idf/console.c" "${dir}/esp-idf/log.c"
             "${dir}/esp-idf/scratch.c" "${dir}/esp-idf/cache_arbiter.c" "${dir}/esp-idf/http.c"
             "${dir}/common/clock_gate.c" "${dir}/common/clock_ntp.c" "${dir}/common/console_text.c"
             "${dir}/common/kv_worker.c" "${dir}/common/port_report.c" "${dir}/common/log_gate.c"
             "${dir}/common/log_store.c" "${dir}/common/http_rules.c" ${native_mqtt}
        INCLUDE_DIRS "${dir}/include" "${dir}/esp-idf/include"
        PRIV_INCLUDE_DIRS "${dir}/common"
        REQUIRES freertos heap log
        PRIV_REQUIRES esp_driver_spi esp_driver_gpio esp_driver_ledc pthread
                      esp_timer esp_hw_support esp_system esp_app_format nvs_flash mbedtls lwip spi_flash
                      http_parser esp_partition app_update bootloader_support esp_driver_uart esp_driver_usb_serial_jtag esp_http_client
                      xiaotai_panel_backend xiaotai_pcm_backend xiaotai_i2c_backend ${cache_priv_requires})
    set_property(SOURCE "${dir}/common/bus.c" "${dir}/common/chip.c"
                 APPEND PROPERTY COMPILE_DEFINITIONS BUS_SPI_PANEL=1)
    set_property(SOURCE "${dir}/common/i2c_shared.c" "${dir}/common/bus.c" "${dir}/common/chip.c"
                 APPEND PROPERTY COMPILE_DEFINITIONS BUS_I2C_SHARED=1)
    if(IDF_TARGET STREQUAL "esp32c3")
        # Do not reserve listeners and controller locks for absent hardware.
        target_compile_definitions(${COMPONENT_LIB} PRIVATE BUS_I2C_PORTS=1 BUS_GPIO_LISTENERS=GPIO_NUM_MAX)
    endif()
    if(NOT CMAKE_BUILD_EARLY_EXPANSION AND CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE)
        partition_table_get_partition_info(slot0 "--partition-type app --partition-subtype ota_0" "size")
        partition_table_get_partition_info(slot1 "--partition-type app --partition-subtype ota_1" "size")
        partition_table_get_partition_info(otadata "--partition-type data --partition-subtype ota" "size")
        if(slot0 AND slot1 AND otadata AND otadata GREATER_EQUAL 8192)
            target_sources(${COMPONENT_LIB} PRIVATE "${dir}/esp-idf/ota_idf.c")
            target_compile_definitions(${COMPONENT_LIB} PRIVATE BUS_OTA=1)
            if(IDF_TARGET MATCHES "^(esp32s3|esp32p4)$")
                target_compile_definitions(${COMPONENT_LIB} PRIVATE BUS_HASH=1)
            endif()
        endif()
    endif()
    if(CONFIG_SPIRAM AND cache_priv_requires)
        target_sources(${COMPONENT_LIB} PRIVATE "${dir}/esp-idf/cache.c")
        target_compile_definitions(${COMPONENT_LIB} PRIVATE BUS_CACHE=1)
    endif()
    if(CONFIG_SOC_I2S_SUPPORTED)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE BUS_PCM=1)
    endif()
    if(IDF_TARGET STREQUAL "esp32s3" AND "xiaotai_dvp_backend" IN_LIST build_components)
        idf_component_optional_requires(PRIVATE xiaotai_dvp_backend)
        set_property(SOURCE "${dir}/common/chip.c" "${dir}/common/bus.c" "${dir}/common/i2c_shared.c"
                     APPEND PROPERTY COMPILE_DEFINITIONS BUS_CAMERA_DVP=1 BUS_DVP_CAPTURE=1)
        if("espressif__esp_new_jpeg" IN_LIST build_components)
            # Keep all native JPEG usage requirements away from mqtt.c.
            idf_component_get_property(jpeg_lib espressif__esp_new_jpeg COMPONENT_LIB)
            add_library(xiaotai_jpeg_backend STATIC "${dir}/esp-idf/codec_jpeg.c")
            target_include_directories(xiaotai_jpeg_backend PRIVATE "${dir}/include" "${dir}/common")
            target_link_libraries(xiaotai_jpeg_backend PRIVATE ${jpeg_lib})
            target_link_libraries(${COMPONENT_LIB} PRIVATE xiaotai_jpeg_backend)
            set(has_jpeg_backend TRUE)
            target_compile_definitions(${COMPONENT_LIB} PRIVATE BUS_CODEC_JPEG=1)
        endif()
    elseif(IDF_TARGET STREQUAL "esp32p4" AND "espressif__esp_video" IN_LIST build_components)
        # Keep video headers and native usage requirements out of mqtt.c.
        idf_component_get_property(video_lib espressif__esp_video COMPONENT_LIB)
        idf_component_get_property(dma_lib esp_driver_dma COMPONENT_LIB)
        idf_component_get_property(i2c_lib esp_driver_i2c COMPONENT_LIB)
        include("${dir}/esp-idf/camera_csi.cmake")
        xiaotai_attach_csi(${COMPONENT_LIB} xiaotai_csi_backend ${video_lib} ${dma_lib} ${i2c_lib})
        set_property(SOURCE "${dir}/common/chip.c"
                     APPEND PROPERTY COMPILE_DEFINITIONS BUS_CAMERA_CSI=1 BUS_CSI_QUEUE=1)
    endif()
    if("espressif__esp-sr" IN_LIST build_components)
        # Contain ESP-SR compile options in its own archive (especially for mqtt.c).
        idf_component_get_property(sr_lib espressif__esp-sr COMPONENT_LIB)
        add_library(xiaotai_aec_backend STATIC "${dir}/esp-idf/codec_aec.c" "${dir}/esp-idf/audio_aec_sr.c")
        target_include_directories(xiaotai_aec_backend PRIVATE "${dir}/include" "${dir}/common")
        target_link_libraries(xiaotai_aec_backend PRIVATE ${sr_lib} idf::heap idf::log)
        target_link_libraries(${COMPONENT_LIB} PRIVATE xiaotai_aec_backend)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE BUS_CODEC_AEC=1)
    endif()
    if(IDF_TARGET STREQUAL "esp32p4" AND CONFIG_SPIRAM AND "espressif__esp_h264" IN_LIST build_components)
        include("${dir}/esp-idf/h264.cmake")
        idf_component_get_property(h264_lib espressif__esp_h264 COMPONENT_LIB)
        xiaotai_attach_h264(${COMPONENT_LIB} "${dir}/esp-idf/h264_native.c" ${h264_lib} idf::log)
        target_sources(${COMPONENT_LIB} PRIVATE "${dir}/esp-idf/codec_h264.c")
        target_compile_definitions(${COMPONENT_LIB} PRIVATE BUS_CODEC_H264=1)
        set(has_h264_backend TRUE)
    endif()
    if(has_jpeg_backend OR has_h264_backend OR "espressif__esp-sr" IN_LIST build_components)
        target_sources(${COMPONENT_LIB} PRIVATE "${dir}/common/codec_stream.c")
    endif()
    if(CONFIG_SOC_MIPI_DSI_SUPPORTED)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE BUS_MIPI_DSI=1)
    endif()
    # The project opts in explicitly and pins esp_tinyusb in its own manifest.
    # An application may already own CDC, even with CONFIG_TINYUSB_CDC_ENABLED.
    if(XIAOTAI_PORT_USB_CDC)
        if(NOT CONFIG_TINYUSB_CDC_ENABLED OR NOT CONFIG_VFS_SUPPORT_IO OR
           NOT "espressif__esp_tinyusb" IN_LIST build_components)
            message(FATAL_ERROR "XIAOTAI_PORT_USB_CDC needs esp_tinyusb with CDC and VFS I/O")
        endif()
        target_sources(${COMPONENT_LIB} PRIVATE "${dir}/esp-idf/usb_cdc.c")
        target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_PORT_USB_CDC=1)
        idf_component_optional_requires(PRIVATE espressif__esp_tinyusb)
        if(CONFIG_IDF_TARGET_ESP32S31)
            target_sources(${COMPONENT_LIB} PRIVATE "${dir}/esp-idf/usb_cdc_s31.c")
            idf_component_optional_requires(PRIVATE esp_hal_wdt)
        endif()
    endif()
    if("espressif__esp_hosted" IN_LIST build_components AND CONFIG_ESP_HOSTED_HOST_TYPE_MCU
       AND CONFIG_ESP_HOSTED_AUTO_CALL_INIT_BEFORE_APP_MAIN AND CONFIG_ESP_HOSTED_HOST_FEAT_SYSTEM_READY)
        include("${dir}/esp-idf/coprocessor.cmake")
        idf_component_get_property(hosted_lib espressif__esp_hosted COMPONENT_LIB)
        xiaotai_attach_coprocessor(${COMPONENT_LIB} "${dir}/esp-idf/coprocessor.c" ${hosted_lib})
        target_compile_definitions(${COMPONENT_LIB} PRIVATE BUS_COPROCESSOR=1)
    endif()
    if(CONFIG_SOC_WIFI_SUPPORTED OR CONFIG_ESP_WIFI_REMOTE_ENABLED)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE BUS_WIFI=1)
    endif()
    if(native_mqtt)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE BUS_NATIVE_MQTT=1)
        idf_component_optional_requires(PRIVATE espressif__mqtt)
        idf_component_get_property(mqtt_dir espressif__mqtt COMPONENT_DIR)
        include("${dir}/esp-idf/mqtt_gate.cmake")
        mqtt_verify("${mqtt_dir}")
        cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL mqtt_check_elf)
        # No user option enables rejection mapping. The generated private
        # header and the mandatory ELF check are installed together.
        file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/mqtt_link_guard.h"
             CONTENT "static const bool mqtt_guarded_build = true;\n")
        target_include_directories(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
        target_include_directories(${COMPONENT_LIB} PRIVATE "${mqtt_dir}/lib/include")
        target_link_options(${COMPONENT_LIB} INTERFACE "LINKER:--wrap=outbox_delete_expired")
    endif()
    # Only the dual-core IDF RISC-V port has this lazy ownership table.
    if(IDF_TARGET MATCHES "^(esp32p4|esp32s31)$" AND CONFIG_FREERTOS_NUMBER_OF_CORES EQUAL 2
       AND NOT CONFIG_FREERTOS_SMP)
        target_sources(${COMPONENT_LIB} PRIVATE "${dir}/esp-idf/coproc_exit_guard.c")
        target_link_options(${COMPONENT_LIB} INTERFACE
                            "LINKER:--wrap=vTaskDelete" "LINKER:--wrap=vTaskDeleteWithCaps")
    endif()
    # Retain early driver log limits even if every app log is compiled out.
    target_link_options(${COMPONENT_LIB} INTERFACE "LINKER:-u,xiaotai_log_start")
    # Nothing calls into esp-idf/cache_arbiter.c; keep its start-up constructor.
    target_link_options(${COMPONENT_LIB} INTERFACE "LINKER:-u,xiaotai_port_cache_arbiter_link")
    # Native projects own their boot contract. Only the shared board needs this constructor.
    if(XIAOTAI_GENERATED_BOARD AND CONFIG_IDF_TARGET_ESP32S31)
        target_sources(${COMPONENT_LIB} PRIVATE "${dir}/esp-idf/boot_s31.c")
        target_link_options(${COMPONENT_LIB} INTERFACE "LINKER:-u,xiaotai_port_s31_clock_link")
    endif()
    # The port never logs a URL, a header or a body (xiaotai/port/http.h); the
    # platform client's DEBUG lines print request and response headers. Hold that
    # one source at INFO whatever the project's log level.
    idf_component_get_property(http_dir esp_http_client COMPONENT_DIR)
    idf_component_get_property(http_lib esp_http_client COMPONENT_LIB)
    if(NOT CMAKE_BUILD_EARLY_EXPANSION AND TARGET "${http_lib}" AND EXISTS "${http_dir}/esp_http_client.c")
        set_property(SOURCE "${http_dir}/esp_http_client.c" TARGET_DIRECTORY ${http_lib} APPEND
                     PROPERTY COMPILE_DEFINITIONS "LOG_LOCAL_LEVEL=ESP_LOG_INFO")
    endif()
    return()
endif()

if(XIAOTAI_PLATFORM_BEKEN OR ARMINO_SOC OR CONFIG_SOC_BK7258)
    include("${CMAKE_CURRENT_LIST_DIR}/beken/CMakeLists.txt")
    return()
endif()

set(port_common common/clock_gate.c common/clock_ntp.c common/console_text.c common/http_rules.c
    common/kv_worker.c common/mqtt_stop.c common/mqtt_config.c common/log_gate.c common/log_store.c)
set(port_host common/pcm_stream.c host/pcm.c
    common/panel.c host/panel_host.c common/camera_csi.c host/camera_csi.c
    common/camera_dvp.c host/camera_dvp.c host/coprocessor.c host/cache.c
    common/bus.c common/i2c_shared.c common/chip.c host/bus_host.c host/os.c host/mem.c host/sys.c host/diag.c host/kv_memory.c host/kv_ro_host.c host/digest.c
    host/clock.c host/console.c host/http.c host/mqtt.c host/scratch.c)
find_package(Threads REQUIRED)
find_package(JPEG QUIET)
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(X264 QUIET IMPORTED_TARGET x264)
endif()
function(xiaotai_port_host_library name)
    add_library(${name} STATIC ${port_host} ${port_common} ${ARGN})
    target_include_directories(${name} PUBLIC include host/include PRIVATE common)
    target_sources(${name} PRIVATE common/codec_stream.c host/codec_aec.c)
    target_compile_definitions(${name} PRIVATE BUS_PCM=1 BUS_CODEC_AEC=1 BUS_I2C_SHARED=1)
    if(X264_FOUND)
        target_sources(${name} PRIVATE host/codec_h264.c)
        target_compile_definitions(${name} PRIVATE BUS_CODEC_H264=1)
        target_link_libraries(${name} PRIVATE PkgConfig::X264)
    endif()
    if(JPEG_FOUND)
        target_sources(${name} PRIVATE host/codec_jpeg.c)
        target_compile_definitions(${name} PRIVATE BUS_CODEC_JPEG=1)
        target_link_libraries(${name} PRIVATE JPEG::JPEG)
    endif()
    target_compile_definitions(${name} PRIVATE BUS_SPI_PANEL=1 BUS_CSI_QUEUE=1 BUS_DVP_CAPTURE=1 XIAOTAI_CLOCK_TEST_CONTROLS=1 BUS_HASH=1 BUS_CACHE=1 BUS_COPROCESSOR=1)
    target_link_libraries(${name} PUBLIC Threads::Threads)
    target_compile_features(${name} PUBLIC c_std_11)
endfunction()
xiaotai_port_host_library(xiaotai_port)
# The same port with event bits built from a critical section and polling
# (common/events_fallback.c), for systems without a native event group.
xiaotai_port_host_library(xiaotai_port_events_fallback common/events_fallback.c)
target_compile_definitions(xiaotai_port_events_fallback PRIVATE XIAOTAI_PORT_EVENTS_FALLBACK=1)

if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
    add_subdirectory(esp-idf/tests)
    add_subdirectory(beken/tests)
    add_subdirectory(byle/tests)
endif()
