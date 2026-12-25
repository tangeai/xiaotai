# SPDX-License-Identifier: MIT
# Shared Beken BK7258 (Armino SMP) 3.0 firmware project.
# Board and product selection come exclusively from XIAOTAI_GENERATED_DIR
# produced by tools/generate_3_0_config.py via tools/build.sh.
cmake_minimum_required(VERSION 3.5)

get_filename_component(XIAOTAI_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)

set(_xt_gen_dir "${XIAOTAI_GENERATED_DIR}")
if(NOT _xt_gen_dir AND DEFINED ENV{XIAOTAI_GENERATED_DIR})
    set(_xt_gen_dir "$ENV{XIAOTAI_GENERATED_DIR}")
endif()
if(NOT _xt_gen_dir)
    message(FATAL_ERROR "firmware/beken/app: XIAOTAI_GENERATED_DIR must be set (invoke via tools/build.sh)")
endif()
get_filename_component(_xt_gen_dir "${_xt_gen_dir}" ABSOLUTE)
set(XIAOTAI_GENERATED_DIR "${_xt_gen_dir}" CACHE PATH "Generated 3.0 board/product config directory" FORCE)

if(NOT EXISTS "${XIAOTAI_GENERATED_DIR}/xiaotai_3_0.cmake")
    message(FATAL_ERROR "firmware/beken/app: missing ${XIAOTAI_GENERATED_DIR}/xiaotai_3_0.cmake")
endif()
include("${XIAOTAI_GENERATED_DIR}/xiaotai_3_0.cmake")

# Only the AP subsystem links the 3.0 application stack; CP stays minimal.
if("$ENV{ARMINO_SOC}" STREQUAL "bk7258_ap" OR "${ARMINO_SOC}" STREQUAL "bk7258_ap" OR
   "$ENV{ARMINO_PATH}" MATCHES "/ap$")
    include("${CMAKE_CURRENT_LIST_DIR}/xiaotai_components.cmake")
    xiaotai_beken_prepare_components("${XIAOTAI_REPO_ROOT}" "${XIAOTAI_GENERATED_DIR}")
    list(APPEND EXTRA_COMPONENTS_DIRS "${XIAOTAI_BEKEN_COMPONENTS_ROOT}")
endif()

include($ENV{ARMINO_TOOLS_PATH}/build_tools/cmake/project.cmake)
project(xiaotai_beken_app)
