cmake_minimum_required(VERSION 3.16)
get_filename_component(root "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(headless_key_host C)
    enable_testing()
    include("${root}/tests/host/xiaotai_host.cmake")
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
endif()

set(policy "${CMAKE_CURRENT_BINARY_DIR}/xiaotai_product_policy_gen.h")
set(product "${root}/products/voice-companion/product.json")
set(board "${CMAKE_CURRENT_LIST_DIR}/input.json")
set(generator "${root}/tools/generate_3_0_config.py")
add_custom_command(OUTPUT "${policy}"
    COMMAND "${Python3_EXECUTABLE}" -B "${generator}" --board "${board}" --product "${product}"
            --out "${CMAKE_CURRENT_BINARY_DIR}"
    DEPENDS "${board}" "${product}" "${generator}" "${root}/tools/firmware/product_policy_codegen.py"
    WORKING_DIRECTORY "${root}" VERBATIM)

add_executable(headless_key_test headless_key_test.c ../headless_key.c
    "${root}/app/ui_core/src/key_gesture.c" "${policy}")
target_include_directories(headless_key_test PRIVATE .. "${CMAKE_CURRENT_BINARY_DIR}"
    "${root}/app/ui_core/include" "${root}/common/framework/include" "${root}/port/include" "${root}/port/host/include")
target_compile_features(headless_key_test PRIVATE c_std_11)
target_compile_options(headless_key_test PRIVATE ${XIAOTAI_HOST_COMPILE_OPTIONS} -UNDEBUG)
target_link_options(headless_key_test PRIVATE ${XIAOTAI_HOST_LINK_OPTIONS})
add_test(NAME headless_key COMMAND headless_key_test)
