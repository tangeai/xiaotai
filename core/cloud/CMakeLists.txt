# SPDX-License-Identifier: MIT
# First binding uses the cloud service and verified identity storage.
# Keep the original loopback and profile entry points for existing callers.
set(cloud_sources src/cloud.c src/first_bind.c)
if(ESP_PLATFORM)
    list(TRANSFORM cloud_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${cloud_sources} INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           REQUIRES xiaotai_api xiaotai_contacts xiaotai_json xiaotai_port
                           PRIV_REQUIRES xiaotai_identity xiaotai_protocol)
    return()
endif()

xiaotai_host_require(xiaotai_identity xiaotai_api xiaotai_contacts xiaotai_protocol xiaotai_json)
add_library(xiaotai_cloud STATIC ${cloud_sources})
target_include_directories(xiaotai_cloud PUBLIC include)
target_link_libraries(xiaotai_cloud PUBLIC xiaotai_api xiaotai_contacts xiaotai_json PRIVATE xiaotai_identity xiaotai_protocol)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
