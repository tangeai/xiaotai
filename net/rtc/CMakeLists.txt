# SPDX-License-Identifier: MIT
# RTC (L3): the public backend contract (include/xiaotai/rtc_backend.h), the
# session core over it (include/xiaotai/rtc_session.h) and a loopback backend
# with no network (include/xiaotai/rtc_loopback.h). Plain C11 on the port's
# error codes; no TiRTC, vendor or RTOS header. The TiRTC backend is its own
# component in tirtc/ and takes only the official files (README.md,
# sources.json).
set(rtc_sources src/rtc_session.c src/rtc_loopback.c)
if(ESP_PLATFORM)
    list(TRANSFORM rtc_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${rtc_sources} INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           REQUIRES xiaotai_port)
    return()
endif()

xiaotai_host_require(xiaotai_port)
add_library(xiaotai_rtc STATIC ${rtc_sources} host/rtc_stub.c)
target_include_directories(xiaotai_rtc PUBLIC include)
target_link_libraries(xiaotai_rtc PUBLIC xiaotai_port)
target_compile_features(xiaotai_rtc PUBLIC c_std_11)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
    add_subdirectory(tirtc)
endif()
