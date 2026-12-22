# SPDX-License-Identifier: MIT
# Host tests of the ESP-IDF port sources, compiled against the stub SDK headers
# in *_idf/. The port pieces they need (clock, memory) come from the test.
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
