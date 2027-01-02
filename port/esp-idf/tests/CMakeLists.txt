# SPDX-License-Identifier: MIT
# Host tests of the ESP-IDF port sources, compiled against the stub SDK headers
# in *_idf/. The port pieces they need (clock, memory) come from the test.
xiaotai_host_test(port_log_idf SOURCES log_idf_test.c ../log.c
                  INCLUDE_ONLY xiaotai_port INCLUDE log_idf)
xiaotai_host_test(port_ota_idf SOURCES ota_idf_test.c ../ota_idf.c ../../common/chip.c
                  ../../tests/chip_suite.c
                  INCLUDE_ONLY xiaotai_port INCLUDE ota_idf ../../common ../../tests)
target_compile_definitions(port_ota_idf PRIVATE BUS_OTA=1 CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=1)
xiaotai_host_test(port_ota_idf_disabled SOURCES ota_idf_test.c ../../common/chip.c
                  INCLUDE_ONLY xiaotai_port INCLUDE ota_idf ../../common ../../tests)
target_compile_definitions(port_ota_idf_disabled PRIVATE XIAOTAI_TEST_NO_OTA=1)

xiaotai_host_test(port_http_idf SOURCES http_idf_test.c ../http.c ../../common/http_rules.c
                  INCLUDE_ONLY xiaotai_port INCLUDE http_idf ../../common)
if(TEST port_http_idf)
    set_tests_properties(port_http_idf PROPERTIES TIMEOUT 30)
endif()
foreach(target port_console_idf port_console_idf_s31)
    xiaotai_host_test(${target} SOURCES console_idf_test.c ../console.c ../usb_cdc.c
                      ../../common/console_text.c INCLUDE_ONLY xiaotai_port INCLUDE console_idf ../../common)
    target_compile_definitions(${target} PRIVATE XIAOTAI_PORT_USB_CDC=1)
endforeach()
target_compile_definitions(port_console_idf_s31 PRIVATE CONFIG_IDF_TARGET_ESP32S31=1)

foreach(target port_i2c_native port_i2c_native_dvp)
    xiaotai_host_test(${target} SOURCES i2c_native_test.c ../bus_idf.c ../i2c_native.c
                      ../../common/i2c_shared.c ../../common/bus.c ../../common/chip.c
                      ../../host/os.c ../../host/mem.c INCLUDE_ONLY xiaotai_port LINK pthread
                      INCLUDE i2c_idf dsi_idf ../include ../../common ../../tests/idf_mock)
    target_link_options(${target} PRIVATE "LINKER:--wrap=xiaotai_mutex_lock")
    target_compile_definitions(${target} PRIVATE BUS_I2C_SHARED=1)
endforeach()
target_compile_definitions(port_i2c_native_dvp PRIVATE BUS_DVP_CAPTURE=1)

foreach(target port_dsi_idf port_dsi_idf_no_iram_timer port_dsi_idf_disabled)
    xiaotai_host_test(${target} SOURCES dsi_idf_test.c ../dsi_idf.c
                      ../../common/chip.c ../../host/os.c ../../host/mem.c
                      INCLUDE_ONLY xiaotai_port LINK pthread
                      INCLUDE dsi_idf ../include ../../common)
endforeach()
foreach(target port_dsi_idf port_dsi_idf_no_iram_timer)
    target_compile_definitions(${target} PRIVATE BUS_MIPI_DSI=1 BUS_CACHE=1)
    target_link_options(${target} PRIVATE LINKER:--wrap=xiaotai_time_us)
endforeach()
target_compile_definitions(port_dsi_idf PRIVATE CONFIG_ESP_TIMER_IN_IRAM=1)
target_compile_definitions(port_dsi_idf_disabled PRIVATE XIAOTAI_TEST_NO_MIPI_DSI=1)

xiaotai_host_test(port_gpio_kvro_idf
                  SOURCES gpio_kvro_idf_test.c ../pins_idf.c ../kv_ro_idf.c
                          ../../common/bus.c ../../common/chip.c
                          ../../host/os.c ../../host/mem.c ../../tests/chip_suite.c
                  INCLUDE_ONLY xiaotai_port LINK pthread
                  INCLUDE gpio_kvro_idf ../include ../../common ../../tests)
target_link_options(port_gpio_kvro_idf PRIVATE "LINKER:--wrap=xiaotai_mem_has_external")

xiaotai_host_test(port_storage_idf SOURCES storage_idf_test.c ../kv_nvs.c ../scratch.c
                  INCLUDE_ONLY xiaotai_port INCLUDE storage_idf gpio_kvro_idf ../../common)

xiaotai_host_test(port_video_decoder_jpeg_idf
                  SOURCES video_decoder_jpeg_idf_test.c ../video_decoder_jpeg.c
                          ../../../hal/src/video_decoder.c ../../../hal/src/hal.c
                  LINK xiaotai_port pthread
                  INCLUDE jpeg_dec_idf .. ../../../hal/include)
target_compile_definitions(port_video_decoder_jpeg_idf PRIVATE
                           XIAOTAI_VIDEO_DECODER=1 XIAOTAI_VIDEO_DECODER_TEST=1)

foreach(case "port_video_encoder_jpeg_idf_rev1:100" "port_video_encoder_jpeg_idf_rev3:301")
    string(REPLACE ":" ";" pair "${case}")
    list(GET pair 0 target)
    list(GET pair 1 rev_min)
    xiaotai_host_test(${target}
                      SOURCES video_encoder_jpeg_idf_test.c ../video_encoder_jpeg.c
                              ../video_decoder_jpeg.c ../../../hal/src/video_encoder.c
                              ../../../hal/src/video_decoder.c ../../../hal/src/hal.c
                      LINK xiaotai_port pthread
                      INCLUDE jpeg_enc_idf .. ../../../hal/include)
    target_compile_definitions(${target} PRIVATE
                               XIAOTAI_VIDEO_ENCODER_JPEG_HW=1
                               XIAOTAI_VIDEO_DECODER=1
                               XIAOTAI_VIDEO_DECODER_TEST=1
                               CONFIG_SOC_JPEG_ENCODE_SUPPORTED=1
                               CONFIG_ESP_REV_MIN_FULL=${rev_min})
endforeach()

xiaotai_host_test(port_ppa_idf
                  SOURCES ppa_idf_test.c ../ppa_idf.c
                  LINK xiaotai_port pthread
                  INCLUDE ppa_idf ..)
target_link_options(port_ppa_idf PRIVATE "LINKER:--wrap=xiaotai_mutex_lock" "LINKER:--wrap=xiaotai_time_us")
target_compile_definitions(port_ppa_idf PRIVATE XIAOTAI_PPA_TEST=1)

# Exercise the same dependency edge as IDF, including Hosted's forced header.
include(../coprocessor.cmake)
add_library(hosted_usage INTERFACE)
target_compile_options(hosted_usage INTERFACE
    "SHELL:-include \"${CMAKE_CURRENT_SOURCE_DIR}/hosted_marker.h\"")
xiaotai_host_test(port_hosted_isolation SOURCES hosted_isolation.c)
xiaotai_attach_coprocessor(port_hosted_isolation hosted_consumer.c hosted_usage)

xiaotai_host_test(port_coprocessor_idf SOURCES coprocessor_idf_test.c ../coprocessor.c ../../common/chip.c
                  INCLUDE_ONLY xiaotai_port INCLUDE coprocessor_idf ../../common)
target_compile_definitions(port_coprocessor_idf PRIVATE BUS_COPROCESSOR=1)
xiaotai_host_test(port_coprocessor_idf_disabled SOURCES coprocessor_idf_test.c ../../common/chip.c
                  INCLUDE_ONLY xiaotai_port INCLUDE ../../common)

xiaotai_host_test(port_codec_jpeg_idf SOURCES codec_jpeg_idf_test.c ../../common/chip.c
                  ../../common/codec_stream.c ../codec_jpeg.c
                  INCLUDE codec_jpeg_idf ../../common ../../tests LINK xiaotai_port)
target_compile_definitions(port_codec_jpeg_idf PRIVATE BUS_CODEC_JPEG=1)

xiaotai_host_test(port_codec_jpeg_length_idf SOURCES codec_jpeg_length_idf_test.c ../../common/chip.c
                  ../../common/codec_stream.c ../codec_jpeg.c
                  INCLUDE codec_jpeg_idf ../../common ../../tests LINK xiaotai_port)
target_compile_definitions(port_codec_jpeg_length_idf PRIVATE BUS_CODEC_JPEG=1)

xiaotai_host_test(port_codec_aec_idf SOURCES ../../tests/codec_aec_test.c ../../common/chip.c
                  ../../common/codec_stream.c ../codec_aec.c aec_stub.c
                  INCLUDE codec_aec_idf ../../common LINK xiaotai_port)
target_compile_definitions(port_codec_aec_idf PRIVATE BUS_CODEC_AEC=1 TEST_AEC_IDF=1)
xiaotai_host_test(port_aec_quad SOURCES aec_quad_test.c ../audio_aec_sr.c
                  INCLUDE aec_quad codec_aec_idf .. LINK xiaotai_port)
target_compile_definitions(port_aec_quad PRIVATE CONFIG_IDF_TARGET_ESP32S3=1 CONFIG_SPIRAM=1
                           CONFIG_SPIRAM_MODE_QUAD=1)
xiaotai_host_test(port_aec_octal SOURCES aec_quad_test.c ../audio_aec_sr.c
                  INCLUDE aec_quad codec_aec_idf .. LINK xiaotai_port)
target_compile_definitions(port_aec_octal PRIVATE CONFIG_IDF_TARGET_ESP32S3=1 CONFIG_SPIRAM=1
                           CONFIG_SPIRAM_MODE_OCT=1)
xiaotai_host_test(port_codec_combined_idf SOURCES codec_jpeg_idf_test.c ../../common/chip.c
                  ../../common/codec_stream.c ../codec_jpeg.c ../codec_aec.c aec_stub.c
                  INCLUDE codec_jpeg_idf codec_aec_idf ../../common ../../tests LINK xiaotai_port)
target_compile_definitions(port_codec_combined_idf PRIVATE BUS_CODEC_AEC=1 BUS_CODEC_JPEG=1)
xiaotai_host_test(port_codec_no_psram_idf SOURCES codec_no_psram_test.c ../../common/codec_stream.c
                  ../../host/codec_aec.c INCLUDE ../../common LINK xiaotai_port)
target_compile_definitions(port_codec_no_psram_idf PRIVATE ESP_PLATFORM=1 BUS_CODEC_JPEG=1 BUS_CODEC_AEC=1
                           xiaotai_mem_has_external=test_has_external)

foreach(target port_codec_h264_idf port_codec_h264_only_idf)
    xiaotai_host_test(${target} SOURCES ../../tests/codec_h264_test.c ../../common/chip.c
                      ../../common/codec_stream.c INCLUDE ../../common LINK xiaotai_port)
    target_compile_definitions(${target} PRIVATE TEST_H264_IDF=1)
endforeach()
target_sources(port_codec_h264_idf PRIVATE ../../host/codec_aec.c)
target_compile_definitions(port_codec_h264_idf PRIVATE BUS_CODEC_AEC=1)

foreach(target port_codec_h264_combined_idf port_codec_h264_jpeg_idf)
    xiaotai_host_test(${target} SOURCES codec_jpeg_idf_test.c ../../common/chip.c
                      ../../common/codec_stream.c ../codec_jpeg.c
                      INCLUDE codec_jpeg_idf ../../common ../../tests LINK xiaotai_port)
    target_compile_definitions(${target} PRIVATE BUS_CODEC_JPEG=1)
endforeach()
target_sources(port_codec_h264_combined_idf PRIVATE ../../host/codec_aec.c)
target_compile_definitions(port_codec_h264_combined_idf PRIVATE BUS_CODEC_AEC=1)
foreach(target port_codec_h264_idf port_codec_h264_only_idf port_codec_h264_combined_idf port_codec_h264_jpeg_idf)
    target_sources(${target} PRIVATE ../codec_h264.c h264_device_test.c)
    target_include_directories(${target} PRIVATE ..)
    target_compile_definitions(${target} PRIVATE BUS_CODEC_H264=1 xiaotai_mem_has_external=h264_external
                               xiaotai_mem_is_external=h264_external_address)
endforeach()

# Simulate a component exporting -include on the production attachment edge.
add_subdirectory(i2c_component)
xiaotai_host_test(port_i2c_isolation SOURCES hosted_isolation.c LINK i2c_component_probe)

include(../h264.cmake)
xiaotai_host_test(port_h264_isolation SOURCES hosted_isolation.c)
xiaotai_attach_h264(port_h264_isolation hosted_consumer.c hosted_usage)

# The SDK surface is private to this test of the native bridge and stream teardown.
xiaotai_host_test(port_h264_native SOURCES h264_native_test.c ../h264_native.c ../codec_h264.c
                  ../../common/codec_stream.c INCLUDE h264_idf ../../common LINK xiaotai_port)
target_compile_definitions(port_h264_native PRIVATE BUS_CODEC_H264=1 xiaotai_mem_has_external=native_external
                           xiaotai_mem_is_external=native_address)

xiaotai_host_test(port_spi_panel_idf SOURCES panel_idf_test.c ../panel_idf.c
                  INCLUDE panel_idf ../../common LINK xiaotai_port)
target_compile_definitions(port_spi_panel_idf PRIVATE PANEL_CO5300=1 PANEL_ST7796=1)

xiaotai_host_test(port_coproc_exit_guard SOURCES coproc_exit_guard_test.c LINK pthread)

include(../camera_csi.cmake)
add_library(csi_native_usage INTERFACE)
target_compile_definitions(csi_native_usage INTERFACE CSI_PRIVATE_VIDEO_FLAGS=1)
target_include_directories(csi_native_usage INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/camera_idf")
foreach(target port_camera_csi_idf port_camera_csi_idf_unicore)
    xiaotai_host_test(${target} SOURCES camera_csi_idf_test.c ../bus_idf.c ../i2c_native.c
                      ../../common/i2c_shared.c ../../common/chip.c
                      INCLUDE_ONLY xiaotai_port INCLUDE camera_idf dsi_idf ../include ../../common LINK pthread)
    target_compile_definitions(${target} PRIVATE BUS_CAMERA_CSI=1 BUS_CSI_QUEUE=1 BUS_CACHE=1 BUS_I2C_SHARED=1)
    xiaotai_attach_csi(${target} backend_${target} csi_native_usage)
endforeach()
target_compile_definitions(port_camera_csi_idf_unicore PRIVATE portNUM_PROCESSORS=1)
target_compile_definitions(backend_port_camera_csi_idf_unicore PRIVATE portNUM_PROCESSORS=1)

foreach(target port_camera_dvp_idf port_camera_dvp_idf_external)
    xiaotai_host_test(${target} SOURCES camera_dvp_idf_test.c ../bus_idf.c ../camera_idf.c
                      ../camera_dvp.c ../../common/camera_dvp.c ../i2c_native.c ../../common/i2c_shared.c
                      ../../common/chip.c ../../common/bus.c
                      INCLUDE_ONLY xiaotai_port INCLUDE dvp_idf camera_idf dsi_idf ../include ../../common)
    target_compile_definitions(${target} PRIVATE BUS_CAMERA_DVP=1 BUS_DVP_CAPTURE=1 BUS_I2C_SHARED=1)
endforeach()
target_compile_definitions(port_camera_dvp_idf_external PRIVATE EXTERNAL_XCLK=1)

# Exercise discovery through the production archive boundary. Compiling all
# sources into the executable hides backwards references on single-pass linkers.
include(../pcm.cmake)
set(pcm_clock xiaotai_time_us=pcm_test_time xiaotai_delay_ms=pcm_test_delay)
set(pcm_devices SOC_I2S_SUPPORTS_TDM=1 CONFIG_CODEC_ES7210_SUPPORT=1 CONFIG_CODEC_AW88298_SUPPORT=1)
add_library(pcm_native_usage INTERFACE)
target_include_directories(pcm_native_usage INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/pcm_idf"
                           "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/idf_mock")
target_compile_definitions(pcm_native_usage INTERFACE ${pcm_devices} CONFIG_ESP_IPC_ENABLE=1)
add_library(pcm_idf_port STATIC ../../common/chip.c)
add_library(xiaotai_pcm_backend STATIC ${pcm_sources})
xiaotai_attach_pcm_stream(xiaotai_pcm_backend)
target_link_libraries(xiaotai_pcm_backend PRIVATE pcm_native_usage hosted_usage)
target_compile_definitions(xiaotai_pcm_backend PRIVATE PCM_CODEC_DEV=1)
target_compile_definitions(pcm_idf_port PRIVATE BUS_PCM=1)
target_link_libraries(pcm_idf_port PRIVATE xiaotai_pcm_backend xiaotai_port)
foreach(target pcm_idf_port xiaotai_pcm_stream xiaotai_pcm_backend)
    target_compile_options(${target} PRIVATE ${XIAOTAI_HOST_COMPILE_OPTIONS})
    target_compile_definitions(${target} PRIVATE ${pcm_clock})
endforeach()
xiaotai_host_test(port_pcm_idf SOURCES pcm_native_test.c pcm_channels.c
                  INCLUDE_ONLY xiaotai_port INCLUDE ../include ../../common LINK pcm_idf_port pcm_native_usage pthread)
target_compile_definitions(port_pcm_idf PRIVATE ${pcm_clock})

foreach(target port_pcm_idf_std port_pcm_idf_adc port_pcm_s3 port_pcm_s3_unicore)
    xiaotai_host_test(${target} SOURCES pcm_native_test.c pcm_channels.c ../pcm_idf.c ../pcm_device.c
                      ../../common/pcm_stream.c ../../common/chip.c
                      INCLUDE pcm_idf ../../tests/idf_mock ../include ../../common LINK xiaotai_port pthread)
    target_compile_definitions(${target} PRIVATE BUS_PCM=1 ${pcm_clock})
endforeach()
target_compile_definitions(port_pcm_idf_adc PRIVATE SOC_I2S_SUPPORTS_TDM=1 PCM_CODEC_DEV=1
                           CONFIG_CODEC_ES7210_SUPPORT=1)

foreach(target port_pcm_s3 port_pcm_s3_unicore)
    target_compile_definitions(${target} PRIVATE CONFIG_IDF_TARGET_ESP32S3=1 PCM_CODEC_DEV=1 ${pcm_devices})
endforeach()
target_compile_definitions(port_pcm_s3 PRIVATE CONFIG_ESP_IPC_ENABLE=1)
target_compile_definitions(port_pcm_s3_unicore PRIVATE CONFIG_FREERTOS_UNICORE=1)

foreach(target port_pcm_s3 port_aec_quad port_aec_octal)
    target_compile_definitions(${target} PRIVATE TEST_FPU_RUNNER=1 CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM=1)
    target_sources(${target} PRIVATE fpu_mock.c ../fpu_runner.c)
    target_include_directories(${target} PRIVATE pcm_idf codec_aec_idf)
endforeach()
target_link_libraries(port_aec_quad PRIVATE pthread)
target_link_libraries(port_aec_octal PRIVATE pthread)
