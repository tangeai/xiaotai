# SPDX-License-Identifier: MIT
# Identity and preferences (L2, include/xiaotai/identity.h, preferences.h): the
# device identity in the storage layout deployed firmware uses, the binding
# generation, and the place registered settings are kept. Plain C11 on the port
# (storage, tasks, memory) and the framework (the setting store its engine init
# installs, the owner-task timer that schedules preference writes); no vendor
# or RTOS header. Saves, erases and preference writes are asynchronous jobs of
# the storage port's worker; only a reload runs on a short-lived task of its
# own. Nothing differs between platforms, so there are no per-platform
# directories.
set(sources src/identity.c src/identity_layout.c src/fingerprint.c src/identity_jobs.c
            src/preferences.c src/preferences_record.c src/setting_store.c)
if(ESP_PLATFORM)
    list(TRANSFORM sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${sources} INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           PRIV_INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/src"
                           REQUIRES xiaotai_port xiaotai_framework)
    return()
endif()

xiaotai_host_require(xiaotai_port xiaotai_framework)
add_library(xiaotai_identity STATIC ${sources})
target_include_directories(xiaotai_identity PUBLIC include PRIVATE src)
target_link_libraries(xiaotai_identity PUBLIC xiaotai_port xiaotai_framework)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
