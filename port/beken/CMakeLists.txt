# SPDX-License-Identifier: MIT
# Beken BK7258 (Armino SMP) L7 unified chip interface implementation.
# Included from port/CMakeLists.txt when building for BK7258 (Armino SMP or
# XIAOTAI_PLATFORM_BEKEN). Reuses port/common/ for bus validation, KV worker,
# clock gate/NTP codec, console framing, HTTP rules, log gate/store, MQTT
# config/stop, and port reporting.

set(_bk_port_dir "${CMAKE_CURRENT_LIST_DIR}/..")
set(_bk_dir "${CMAKE_CURRENT_LIST_DIR}")

set(XIAOTAI_PORT_BEKEN_SRCS
    "${_bk_port_dir}/common/bus.c"
    "${_bk_port_dir}/common/clock_gate.c"
    "${_bk_port_dir}/common/clock_ntp.c"
    "${_bk_port_dir}/common/console_text.c"
    "${_bk_port_dir}/common/http_rules.c"
    "${_bk_port_dir}/common/kv_worker.c"
    "${_bk_port_dir}/common/log_gate.c"
    "${_bk_port_dir}/common/log_store.c"
    "${_bk_port_dir}/common/mqtt_config.c"
    "${_bk_port_dir}/common/mqtt_stop.c"
    "${_bk_port_dir}/common/port_report.c"
    "${_bk_dir}/chip_bk.c"
    "${_bk_dir}/i2c_lock.c"
    "${_bk_dir}/bus_bk.c"
    "${_bk_dir}/pins_bk.c"
    "${_bk_dir}/os.c"
    "${_bk_dir}/mem.c"
    "${_bk_dir}/sys.c"
    "${_bk_dir}/diag.c"
    "${_bk_dir}/digest.c"
    "${_bk_dir}/scratch.c"
    "${_bk_dir}/kv_ef.c"
    "${_bk_dir}/log.c"
    "${_bk_dir}/console.c"
    "${_bk_dir}/clock.c"
    "${_bk_dir}/wifi.c"
    "${_bk_dir}/tls_ca.c"
    "${_bk_dir}/http.c"
    "${_bk_dir}/mqtt.c"
    "${_bk_dir}/mqtt_transport.c"
    "${_bk_dir}/mqtt_packets.c"
    "${_bk_dir}/pcm.c"
    "${_bk_dir}/codec.c"
    "${_bk_dir}/display.c"
    "${_bk_dir}/camera.c"
)

set(XIAOTAI_PORT_BEKEN_INCLUDE_DIRS
    "${_bk_port_dir}/include"
    "${_bk_dir}/include"
)

set(XIAOTAI_PORT_BEKEN_PRIV_INCLUDE_DIRS
    "${_bk_port_dir}/common"
    "${_bk_dir}"
)

if(COMMAND armino_component_register)
    armino_component_register(
        SRCS "${XIAOTAI_PORT_BEKEN_SRCS}"
        INCLUDE_DIRS "${XIAOTAI_PORT_BEKEN_INCLUDE_DIRS}"
        PRIV_INCLUDE_DIRS "${XIAOTAI_PORT_BEKEN_PRIV_INCLUDE_DIRS}"
        PRIV_REQUIRES
            bk_common
            bk_cli
            bk_rtos
            bk_wifi
            bk_netif
            lwip_intf_v2_1
            easy_flash
            multimedia
            audio_record
            audio_play
            bk_display
            bk_peripheral
            psa_mbedtls
    )
elseif(XIAOTAI_PLATFORM_BEKEN)
    add_library(xiaotai_port STATIC ${XIAOTAI_PORT_BEKEN_SRCS})
    target_include_directories(xiaotai_port
        PUBLIC ${XIAOTAI_PORT_BEKEN_INCLUDE_DIRS}
        PRIVATE ${XIAOTAI_PORT_BEKEN_PRIV_INCLUDE_DIRS}
    )
    target_compile_features(xiaotai_port PUBLIC c_std_11)
endif()
