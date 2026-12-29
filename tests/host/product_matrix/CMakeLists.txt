# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.20)
project(product_matrix C CXX)
set(CMAKE_C_STANDARD 11)
include("${XT_GENERATED}/xiaotai_3_0.cmake")
include(../xiaotai_host.cmake)
if(NOT XIAOTAI_HOST_SANITIZE)
    message(FATAL_ERROR "The product matrix requires ASan and UBSan")
endif()
if(APPLE)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(wrapper "${CMAKE_CURRENT_LIST_DIR}/../support/darwin_link.py")
    set(CMAKE_C_LINK_EXECUTABLE "\"${Python3_EXECUTABLE}\" \"${wrapper}\" ${CMAKE_C_LINK_EXECUTABLE}")
endif()
enable_testing()
add_compile_options(${XIAOTAI_HOST_COMPILE_OPTIONS} -UNDEBUG)
add_link_options(${XIAOTAI_HOST_LINK_OPTIONS})

function(matrix_case name target)
    add_test(NAME "${name}" COMMAND "${target}" ${ARGN})
    set_tests_properties("${name}" PROPERTIES LABELS product_matrix TIMEOUT 30
        ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0;UBSAN_OPTIONS=halt_on_error=1;XIAOTAI_HOST_LOG_QUIET=1")
endfunction()

set(live "${XIAOTAI_ROOT}/core/live")
if(XT_CONTROL_ONLY)
    if(NOT XIAOTAI_FEATURE_REMOTE_CONTROL OR XIAOTAI_FEATURE_LIVE_VIEW OR XIAOTAI_FEATURE_VIDEO_CALL
       OR "xiaotai_hal_camera" IN_LIST XIAOTAI_COMPONENTS)
        message(FATAL_ERROR "Expected remote control without video on the camera-free board")
    endif()
    xiaotai_host_require(xiaotai_desk xiaotai_hal)
    add_executable(matrix_control control.c)
    target_include_directories(matrix_control PRIVATE "${live}/tests" "${XT_GENERATED}")
    target_link_options(matrix_control PRIVATE LINKER:--wrap=xiaotai_lease_request)
    target_link_libraries(matrix_control PRIVATE xiaotai_desk xiaotai_hal)
    matrix_case(remote_control matrix_control)
    add_custom_target(matrix DEPENDS matrix_control)
    return()
endif()

# Reuse the existing host doubles and their link wrappers. Only build our
# probes, and link the real desk (XT_GENERATED), never the policy_desk mock.
set(XIAOTAI_HOST_TESTS ON)
xiaotai_host_require(xiaotai_desk xiaotai_hal xiaotai_net xiaotai_ui_core)
get_target_property(desk_dir xiaotai_desk BINARY_DIR)
add_executable(matrix_live live.c "${live}/tests/view_devices.c"
    "${XIAOTAI_ROOT}/core/media/tests/camera_fixture.c")
target_compile_definitions(matrix_live PRIVATE TEST_PRODUCT_POLICY=1)
target_include_directories(matrix_live PRIVATE "${live}/tests" "${XT_GENERATED}" "${desk_dir}/policy"
    "$<TARGET_PROPERTY:desk_live_business,INCLUDE_DIRECTORIES>")
target_link_options(matrix_live PRIVATE "$<TARGET_PROPERTY:live_policy_calls,LINK_OPTIONS>")
target_link_libraries(matrix_live PRIVATE xiaotai_desk xiaotai_hal)
foreach(scenario answer mismatch voice skill)
    matrix_case("${scenario}" matrix_live "${XT_EXPECT}" "${scenario}")
endforeach()
if(XT_EXPECT STREQUAL "elderly-care")
    matrix_case(untrusted matrix_live "${XT_EXPECT}" untrusted)
endif()

add_executable(matrix_keys keys.c "${XIAOTAI_ROOT}/app/ui_core/src/key_gesture.c")
ui_key_policy(matrix_keys "${XT_GENERATED}")
target_include_directories(matrix_keys PRIVATE "${XIAOTAI_ROOT}/app/ui_core/include"
    "$<TARGET_PROPERTY:xiaotai_framework,INTERFACE_INCLUDE_DIRECTORIES>"
    "$<TARGET_PROPERTY:xiaotai_port,INTERFACE_INCLUDE_DIRECTORIES>")
matrix_case(keys matrix_keys "${XT_EXPECT}")

target_compile_definitions(xiaotai_net PRIVATE XIAOTAI_BRANDING_POLICY_HEADER="xiaotai_product_policy_gen.h")
target_include_directories(xiaotai_net PRIVATE "${XT_GENERATED}")
add_executable(matrix_branding branding.c)
target_include_directories(matrix_branding PRIVATE "${XIAOTAI_ROOT}/net/tests" "${XT_GENERATED}"
    "$<TARGET_PROPERTY:net_portal,INCLUDE_DIRECTORIES>")
target_link_options(matrix_branding PRIVATE "$<TARGET_PROPERTY:net_portal,LINK_OPTIONS>")
target_link_libraries(matrix_branding PRIVATE xiaotai_net)
matrix_case(branding matrix_branding "${XT_EXPECT}")
add_custom_target(matrix DEPENDS matrix_live matrix_keys matrix_branding)
