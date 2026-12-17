# SPDX-License-Identifier: MIT
# Host tests of the ESP-IDF port sources, compiled against the stub SDK headers
# in *_idf/. The port pieces they need (clock, memory) come from the test.
xiaotai_host_test(port_http_idf SOURCES http_idf_test.c ../http.c ../../common/http_rules.c
                  INCLUDE_ONLY xiaotai_port INCLUDE http_idf ../../common)
if(TEST port_http_idf)
    set_tests_properties(port_http_idf PROPERTIES TIMEOUT 30)
endif()
