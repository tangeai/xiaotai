# SPDX-License-Identifier: MIT
# Host unit tests for port/beken/ compiled against minimal mock Armino headers
# in mock_armino/. Exercises capability discovery, SPI/D4 QSPI1, GPIO42/43
# I2C + camera SCCB shared mutex, H.264 IDR keyframe, GPIO task IRQ, PWM,
# display/PCM/codec channels, EasyFlash KV, and BK7258 mem/sys/log/scratch/console.

xiaotai_host_test(port_beken_chip_bus
    SOURCES
        beken_chip_bus_test.c
        ../chip_bk.c
        ../i2c_lock.c
        ../bus_bk.c
        ../pins_bk.c
        ../camera.c
        ../display.c
        ../pcm.c
        ../codec.c
        ../../common/bus.c
        ../../host/os.c
        ../../host/mem.c
        ../../tests/chip_suite.c
    INCLUDE_ONLY xiaotai_port
    INCLUDE mock_armino .. ../include ../../common ../../tests)
target_compile_definitions(port_beken_chip_bus PRIVATE XIAOTAI_BEKEN_HOST_TEST=1)
target_link_libraries(port_beken_chip_bus PRIVATE Threads::Threads)

xiaotai_host_test(port_beken_kv_ef
    SOURCES
        beken_kv_ef_test.c
        ../kv_ef.c
        ../../common/kv_worker.c
        ../../common/log_gate.c
        ../../host/os.c
        ../../host/mem.c
    INCLUDE_ONLY xiaotai_port
    INCLUDE mock_armino .. ../include ../../common)
target_compile_definitions(port_beken_kv_ef PRIVATE XIAOTAI_BEKEN_HOST_TEST=1)
target_link_libraries(port_beken_kv_ef PRIVATE Threads::Threads)

xiaotai_host_test(port_beken_runtime
    SOURCES
        beken_runtime_test.c
        ../mem.c
        ../sys.c
        ../log.c
        ../scratch.c
        ../console.c
        ../../common/log_gate.c
        ../../common/console_text.c
        ../../host/os.c
    INCLUDE_ONLY xiaotai_port
    INCLUDE mock_armino .. ../include ../../common)
target_compile_definitions(port_beken_runtime PRIVATE XIAOTAI_BEKEN_HOST_TEST=1)
target_link_libraries(port_beken_runtime PRIVATE Threads::Threads)
