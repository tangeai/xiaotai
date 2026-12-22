# SPDX-License-Identifier: MIT
# L4 hardware abstraction: part interfaces (include/xiaotai/hal.h), the board
# as a C function table (include/xiaotai/board_ops.h) and the query layer
# (src/hal.c). Plain C11; the selected board package defines
# xiaotai_board_selected().
if(ESP_PLATFORM)
    idf_component_register(SRCS "${CMAKE_CURRENT_LIST_DIR}/src/hal.c"
                           INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           REQUIRES xiaotai_port)
    return()
endif()

xiaotai_host_require(xiaotai_port)
add_library(xiaotai_hal STATIC src/hal.c)
target_include_directories(xiaotai_hal PUBLIC include)
target_link_libraries(xiaotai_hal PUBLIC xiaotai_port)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
    add_subdirectory(drivers)
endif()
