# SPDX-License-Identifier: MIT
# Compile the suite with each fixture's sanitizer and platform flags.
add_library(port_conformance_suite INTERFACE)
target_sources(port_conformance_suite INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/capability_suite.c" "${CMAKE_CURRENT_SOURCE_DIR}/chip_suite.c")
target_include_directories(port_conformance_suite INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}")
xiaotai_host_test(port_conformance SOURCES port_conformance.c LINK port_conformance_suite xiaotai_port)
if(TEST port_conformance AND NOT APPLE) # Apple ASan has no LeakSanitizer
    set_tests_properties(port_conformance PROPERTIES ENVIRONMENT "ASAN_OPTIONS=detect_leaks=1")
endif()
xiaotai_host_test(port_events_fallback SOURCES port_conformance.c LINK port_conformance_suite xiaotai_port_events_fallback)
xiaotai_host_test(port_stack_guard SOURCES stack_guard_test.c LINK xiaotai_port)
target_link_options(port_stack_guard PRIVATE "LINKER:--wrap=xiaotai_mem_has_external")
xiaotai_host_test(port_mem_ledger SOURCES mem_ledger_host_test.c LINK xiaotai_port)
xiaotai_host_test(port_digest SOURCES digest_test.c LINK xiaotai_port)
xiaotai_host_test(port_hash SOURCES hash_test.c LINK xiaotai_port)
# Compile discovery outside the full port target, without BUS_HASH.
xiaotai_host_test(port_hash_absent SOURCES hash_absent_test.c ../common/chip.c chip_suite.c LINK xiaotai_port)
xiaotai_host_test(port_log SOURCES log_test.c LINK xiaotai_port)
# Native loopback tests need the development packages only on Linux.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CROSSCOMPILING)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(XT_PORT_MQTT QUIET IMPORTED_TARGET libmosquitto>=2.0)
        pkg_check_modules(XT_PORT_HTTP QUIET IMPORTED_TARGET libcurl>=7.85)
    endif()
    if(TARGET PkgConfig::XT_PORT_HTTP)
        xiaotai_host_test(port_linux_http_stream
            SOURCES ../linux/tests/http_stream_test.c ../linux/http.c
            INCLUDE ../common LINK xiaotai_port PkgConfig::XT_PORT_HTTP)
    endif()
    if(TARGET PkgConfig::XT_PORT_MQTT)
        xiaotai_host_test(port_linux_mqtt
            SOURCES ../linux/tests/mqtt_lifecycle_test.c ../linux/mqtt.c
            INCLUDE ../common LINK xiaotai_port PkgConfig::XT_PORT_MQTT)
        target_link_options(port_linux_mqtt PRIVATE
            "LINKER:--wrap=mosquitto_loop_write" "LINKER:--wrap=mosquitto_connect"
            "LINKER:--wrap=mosquitto_subscribe_multiple" "LINKER:--wrap=mosquitto_publish"
            "LINKER:--wrap=mosquitto_publish_callback_set")
        if(TARGET PkgConfig::XT_PORT_HTTP)
            xiaotai_host_test(port_linux_transport
                SOURCES ../linux/tests/transport_test.c ../linux/http.c ../linux/mqtt.c
                INCLUDE ../common LINK xiaotai_port PkgConfig::XT_PORT_HTTP PkgConfig::XT_PORT_MQTT)
            target_link_options(port_linux_transport PRIVATE
                "LINKER:--wrap=curl_slist_append" "LINKER:--wrap=curl_slist_free_all" "LINKER:--wrap=free")
        else()
            message(STATUS "Linux HTTP loopback test requires libcurl >= 7.85")
        endif()
    else()
        message(STATUS "Linux transport loopback tests require pkg-config and libmosquitto >= 2.0")
    endif()
endif()

xiaotai_host_test(port_http SOURCES http_test.c LINK xiaotai_port)
xiaotai_host_test(port_mqtt SOURCES mqtt_test.c LINK xiaotai_port INCLUDE ../common)
target_link_options(port_mqtt PRIVATE "LINKER:--wrap=xiaotai_mem_free")
xiaotai_host_test(port_console SOURCES console_test.c LINK xiaotai_port)
xiaotai_host_test(port_cond_wait SOURCES ../host/tests/cond_wait_test.c LINK xiaotai_port TIMEOUT 5)
xiaotai_host_test(port_console_sigpipe SOURCES ../host/tests/console_sigpipe_test.c LINK xiaotai_port TIMEOUT 10)
add_test(NAME port_console_stdio COMMAND port_console stdio)
add_test(NAME port_console_early COMMAND port_console early)
set_tests_properties(port_console_stdio port_console_early PROPERTIES LABELS port TIMEOUT 10)
xiaotai_host_test(port_clock SOURCES clock_test.c LINK xiaotai_port TIMEOUT 15)
target_link_options(port_clock PRIVATE "LINKER:--wrap=setenv")
xiaotai_host_test(port_clock_ntp SOURCES clock_ntp_test.c LINK xiaotai_port INCLUDE ../common)
xiaotai_host_test(port_kv SOURCES kv_test.c LINK xiaotai_port)
xiaotai_host_test(port_kv_stress SOURCES kv_stress_test.c LINK xiaotai_port INCLUDE ../common)
xiaotai_host_test(port_mem_host SOURCES mem_host_test.c LINK xiaotai_port)
xiaotai_host_test(port_atomic_shim SOURCES atomic_shim_test.c INCLUDE_ONLY xiaotai_port)
target_compile_definitions(port_atomic_shim PRIVATE XIAOTAI_PORT_ATOMIC_HEADER="atomic_shim_test.h")
target_include_directories(port_atomic_shim PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
xiaotai_host_test(port_mqtt_lifecycle SOURCES mqtt_lifecycle_test.c LINK xiaotai_port)
target_link_options(port_mqtt_lifecycle PRIVATE "LINKER:--wrap=xiaotai_mem_calloc"
    "LINKER:--wrap=xiaotai_mem_free" "LINKER:--wrap=xiaotai_task_create"
    "LINKER:--wrap=xiaotai_time_us" "LINKER:--wrap=xiaotai_events_wait")
# Keep filesystem and local socket tests off non-Linux build hosts. The
# socket test uses the existing simulated OS until a native image is built.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CROSSCOMPILING)
    xiaotai_host_test(port_linux_storage
        SOURCES ../linux/tests/kv_file_test.c ../linux/kv_file.c
        INCLUDE ../include ../common)
    xiaotai_host_test(port_linux_local
        SOURCES ../linux/tests/local_test.c ../linux/local.c
        LINK xiaotai_port)
    xiaotai_host_test(port_linux_process
        SOURCES ../linux/tests/process_test.c ../linux/process.c)
endif()

# Exercise the Linux stream tables without a vendor SDK, framebuffer or devices.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CROSSCOMPILING)
    xiaotai_host_test(port_linux_streams
        SOURCES ../linux/tests/streams_test.c ../linux/chip.c ../linux/av_streams.c
                ../linux/panel_stream.c chip_suite.c
        INCLUDE . ../linux/include LINK xiaotai_port)
    target_compile_definitions(port_linux_streams PRIVATE XIAOTAI_PORT_DISPLAY=1 XIAOTAI_PORT_TOUCH=1)
    # Only the platform calls are doubled. Exercise the same C/C++ boundaries,
    # discovery table and dispatchers as on the device, without a vendor SDK.
    xiaotai_host_test(port_linux_accelerators
        SOURCES ../linux/tests/accelerators_test.c ../linux/chip.c ../linux/cover_stream.c
                ../linux/tensor.c ../linux/tensor_micro.cpp ../linux/rv1106/tensor_accelerator.c chip_suite.c
        INCLUDE . ../linux ../linux/include ../linux/tests/inference LINK xiaotai_port)
    target_compile_definitions(port_linux_accelerators PRIVATE
        XIAOTAI_PORT_COVER=1 XIAOTAI_PORT_TENSOR=1 XT_MICRO_SLOT=0 XT_ACCELERATOR_SLOT=1
        XT_ACCELERATOR_MODEL="/dev/null")
    target_compile_options(port_linux_accelerators PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:-fexceptions>")
    target_link_options(port_linux_accelerators PRIVATE
        "LINKER:--wrap=dlopen" "LINKER:--wrap=dlsym" "LINKER:--wrap=dlclose")
    xiaotai_host_test(port_linux_touch SOURCES ../linux/tests/touch_test.c ../linux/rv1106/touch.c
        INCLUDE ../linux/include ../include)
    target_compile_definitions(port_linux_touch PRIVATE XT_TOUCH_WIDTH=800 XT_TOUCH_HEIGHT=480)
    target_link_options(port_linux_touch PRIVATE "LINKER:--wrap=ioctl")
    xiaotai_host_test(port_linux_display SOURCES ../linux/tests/display_test.c ../linux/rv1106/display.c
        INCLUDE ../linux/include ../include)
    target_link_libraries(port_linux_display PRIVATE pthread)
    target_link_options(port_linux_display PRIVATE "LINKER:--wrap=ioctl")
    xiaotai_host_test(port_linux_device SOURCES ../linux/tests/device_test.c ../linux/rv1106/attach.c
        INCLUDE ../linux ../linux/include ../include)
    target_link_libraries(port_linux_device PRIVATE ${CMAKE_DL_LIBS})
    xiaotai_host_test(port_linux_media_lease
        SOURCES ../linux/tests/media_lease_test.c ../linux/rv1106/media_lease.c)
endif()

xiaotai_host_test(port_chip_contract SOURCES chip_contract.c chip_suite.c INCLUDE_ONLY xiaotai_port)
configure_file(dvp_contract.c dvp_contract.cpp COPYONLY)
xiaotai_host_test(port_dvp_contract SOURCES dvp_contract.c chip_suite.c INCLUDE_ONLY xiaotai_port)
xiaotai_host_test(port_dvp_contract_cpp17 SOURCES "${CMAKE_CURRENT_BINARY_DIR}/dvp_contract.cpp" chip_suite.c
                  INCLUDE . INCLUDE_ONLY xiaotai_port)
set_target_properties(port_dvp_contract port_dvp_contract_cpp17 PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS OFF CXX_STANDARD 17 CXX_EXTENSIONS OFF)
target_compile_options(port_dvp_contract PRIVATE -Wpedantic)
target_compile_options(port_dvp_contract_cpp17 PRIVATE -Wpedantic)
xiaotai_host_test(port_pcm_contract SOURCES pcm_contract.c chip_suite.c INCLUDE_ONLY xiaotai_port)
set_target_properties(port_pcm_contract PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS OFF)
target_compile_options(port_pcm_contract PRIVATE -Wpedantic)
configure_file(pcm_contract.c pcm_contract.cpp COPYONLY)
xiaotai_host_test(port_pcm_contract_cpp17 SOURCES "${CMAKE_CURRENT_BINARY_DIR}/pcm_contract.cpp" chip_suite.c
                  INCLUDE . INCLUDE_ONLY xiaotai_port)
set_target_properties(port_pcm_contract_cpp17 PROPERTIES CXX_STANDARD 17 CXX_EXTENSIONS OFF)
target_compile_options(port_pcm_contract_cpp17 PRIVATE -Wpedantic)
xiaotai_host_test(port_coprocessor_contract SOURCES coprocessor_contract.c chip_suite.c LINK xiaotai_port)
xiaotai_host_test(port_bus SOURCES bus_test.c chip_suite.c LINK xiaotai_port)
target_link_options(port_bus PRIVATE "LINKER:--wrap=pthread_mutex_lock" "LINKER:--wrap=pthread_mutex_unlock")

xiaotai_host_test(port_i2c_shared SOURCES i2c_shared_test.c LINK xiaotai_port)
configure_file(i2c_contract.c i2c_contract.cpp COPYONLY)
xiaotai_host_test(port_i2c_contract SOURCES i2c_contract.c chip_suite.c INCLUDE_ONLY xiaotai_port)
xiaotai_host_test(port_i2c_contract_cpp17 SOURCES "${CMAKE_CURRENT_BINARY_DIR}/i2c_contract.cpp" chip_suite.c
    INCLUDE . INCLUDE_ONLY xiaotai_port)
set_target_properties(port_i2c_contract port_i2c_contract_cpp17 PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS OFF CXX_STANDARD 17 CXX_EXTENSIONS OFF)
target_compile_options(port_i2c_contract PRIVATE -Wpedantic)
target_compile_options(port_i2c_contract_cpp17 PRIVATE -Wpedantic)

# Separate native executables. Keep the simulated host port and other targets
# out of these links, including their clocks and memory fault fixtures.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CROSSCOMPILING)
    set(native_linux_sources ../linux/os.c ../linux/mem.c)
    xiaotai_host_test(port_linux_tasks
        SOURCES ../linux/tests/task_lifetime_test.c ${native_linux_sources}
        INCLUDE ../include)
    xiaotai_host_test(port_linux_os
        SOURCES ../linux/tests/os_test.c ../linux/clock.c ../common/clock_gate.c ${native_linux_sources}
        INCLUDE ../include ../common)
    target_link_options(port_linux_os PRIVATE "LINKER:--wrap=adjtimex" "LINKER:--wrap=pthread_mutexattr_setprotocol")
    xiaotai_host_test(port_linux_clock_observer
        SOURCES ../linux/tests/clock_observer_test.c ../linux/clock.c ../common/clock_gate.c ${native_linux_sources}
        INCLUDE ../include ../common)
    target_link_options(port_linux_clock_observer PRIVATE "LINKER:--wrap=clock_gettime" "LINKER:--wrap=adjtimex")
    xiaotai_host_test(port_linux_queue_deadline
        SOURCES ../linux/tests/queue_deadline_test.c ${native_linux_sources}
        INCLUDE ../include)
    target_compile_options(port_linux_queue_deadline PRIVATE -fno-builtin-memcpy)
    target_link_options(port_linux_queue_deadline PRIVATE
        "LINKER:--wrap=memcpy" "LINKER:--wrap=pthread_mutex_lock" "LINKER:--wrap=pthread_cond_timedwait")
    xiaotai_host_test(port_linux_console
        SOURCES ../linux/tests/console_test.c ../linux/console.c ../common/console_text.c ${native_linux_sources}
        INCLUDE ../include ../common)
    target_compile_definitions(port_linux_console PRIVATE XIAOTAI_TEST_POLL_HANGUP=1)
    target_link_options(port_linux_console PRIVATE "LINKER:--wrap=poll" "LINKER:--wrap=__poll_chk")
    foreach(name port_linux_tasks port_linux_os port_linux_clock_observer port_linux_console port_linux_queue_deadline)
        target_link_libraries(${name} PRIVATE pthread)
    endforeach()
endif()

# Keep SDK mocks local to their fixtures. Reuse the platform test translation
# units for their native symbols without invoking their standalone test mains.
set_source_files_properties(../byle/tests/gpio_test.c ../beken/tests/beken_chip_bus_test.c
    PROPERTIES COMPILE_DEFINITIONS main=platform_fixture_main)
xiaotai_host_test(port_conformance_byle
    SOURCES platform_conformance.c ../byle/tests/gpio_test.c ../byle/gpio.c
    INCLUDE_ONLY xiaotai_port INCLUDE ../byle/tests ../byle/include ../common
    LINK port_conformance_suite)
target_compile_definitions(port_conformance_byle PRIVATE XIAOTAI_BYLE_GPIO_SDK_HEADER="mock_gpio.h")

xiaotai_host_test(port_conformance_beken
    SOURCES platform_conformance.c ../beken/tests/beken_chip_bus_test.c
        ../beken/chip_bk.c ../beken/i2c_lock.c ../beken/bus_bk.c ../beken/pins_bk.c
        ../beken/camera.c ../beken/display.c ../beken/pcm.c ../beken/codec.c
        ../common/bus.c ../host/os.c ../host/mem.c
    INCLUDE_ONLY xiaotai_port
    INCLUDE ../beken/tests/mock_armino ../beken ../beken/include ../common ../host/include
    LINK port_conformance_suite Threads::Threads)
target_compile_definitions(port_conformance_beken PRIVATE
    XIAOTAI_BEKEN_HOST_TEST=1 XIAOTAI_BK_DISABLE_DEFAULT_CA=1)

set(idf_stream_sources idf_stream_test.c ../common/chip.c)
set(idf_pcm_sources ../common/pcm_stream.c ../esp-idf/pcm_idf.c ../esp-idf/pcm_device.c
    ../esp-idf/tests/pcm_channels.c)
foreach(camera DVP CSI)
    xiaotai_host_test(port_conformance_idf_${camera}
        SOURCES ${idf_stream_sources} ${idf_pcm_sources} ../esp-idf/camera_idf.c
        INCLUDE idf_mock ../esp-idf/include ../esp-idf/tests/pcm_idf ../common LINK port_conformance_suite xiaotai_port)
    target_compile_definitions(port_conformance_idf_${camera} PRIVATE BUS_I2S=1 BUS_CAMERA_${camera}=1 SOC_I2S_SUPPORTS_TDM=1)

    xiaotai_host_test(port_conformance_idf_${camera}_only
        SOURCES ${idf_stream_sources} ../esp-idf/camera_idf.c
        INCLUDE idf_mock ../esp-idf/include LINK port_conformance_suite xiaotai_port)
    target_compile_definitions(port_conformance_idf_${camera}_only PRIVATE BUS_CAMERA_${camera}=1)
endforeach()

xiaotai_host_test(port_conformance_idf_NONE
    SOURCES ${idf_stream_sources} ${idf_pcm_sources}
    INCLUDE idf_mock ../esp-idf/include ../esp-idf/tests/pcm_idf ../common LINK port_conformance_suite xiaotai_port)
target_compile_definitions(port_conformance_idf_NONE PRIVATE BUS_I2S=1)

xiaotai_host_test(port_cache SOURCES cache_test.c LINK xiaotai_port)
xiaotai_host_test(port_cache_idf SOURCES cache_test.c ../common/chip.c ../esp-idf/cache.c
    INCLUDE ../esp-idf/tests/ppa_idf idf_mock ../common LINK xiaotai_port)
target_compile_definitions(port_cache_idf PRIVATE BUS_CACHE=1 TEST_CACHE_IDF=1)

if(JPEG_FOUND)
    xiaotai_host_test(port_codec_jpeg_host SOURCES codec_jpeg_host.c LINK xiaotai_port)
endif()

xiaotai_host_test(port_codec_aec_host SOURCES codec_aec_test.c LINK xiaotai_port)
xiaotai_host_test(port_codec_aec_failure SOURCES codec_aec_failure.c ../common/codec_stream.c
                  INCLUDE ../common LINK xiaotai_port)
target_compile_definitions(port_codec_aec_failure PRIVATE BUS_CODEC_AEC=1)

if(X264_FOUND)
    xiaotai_host_test(port_codec_h264_host SOURCES codec_h264_test.c LINK xiaotai_port)
endif()

xiaotai_host_test(port_spi_panel SOURCES spi_panel_test.c LINK xiaotai_port)
xiaotai_host_test(port_camera_csi SOURCES camera_csi_test.c LINK xiaotai_port)
xiaotai_host_test(port_camera_dvp SOURCES camera_dvp_test.c LINK xiaotai_port)

xiaotai_host_test(port_pcm_duplex SOURCES pcm_duplex_test.c LINK xiaotai_port)
