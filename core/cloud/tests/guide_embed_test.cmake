# SPDX-License-Identifier: MIT
# A synthetic stand-in inside the build tree. Never edit the product recording.
cmake_minimum_required(VERSION 3.16)
set(src "${CMAKE_CURRENT_BINARY_DIR}/guide_fixture")
set(out "${src}/build")
set(asset "${src}/product/assets/audio/prompts/wechat_auth_guide_8k.wav")
file(MAKE_DIRECTORY "${src}/product/assets/audio/prompts")
configure_file("${CMAKE_CURRENT_LIST_DIR}/../assembly/local_guide.cmake"
    "${src}/core/cloud/assembly/local_guide.cmake" COPYONLY)
file(WRITE "${src}/CMakeLists.txt" [=[
cmake_minimum_required(VERSION 3.16)
project(embed C)
include(core/cloud/assembly/local_guide.cmake)
add_executable(readback readback.c)
xiaotai_target_local_guide(readback "${policy}")
]=])
file(WRITE "${src}/readback.c" [=[
#include <stdio.h>
#if XIAOTAI_LOCAL_WECHAT_GUIDE
#include "wechat_guide_data.h"
int main(void) { return fwrite(wechat_guide_data, 1, sizeof wechat_guide_data, stdout) != sizeof wechat_guide_data; }
#else
int main(void) { return puts("off") < 0; }
#endif
]=])
function(run)
    execute_process(COMMAND ${ARGV} RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "fixture command failed: ${ARGV}")
    endif()
endfunction()
function(check expected)
    run("${CMAKE_COMMAND}" --build "${out}")
    execute_process(COMMAND "${out}/readback" RESULT_VARIABLE rc OUTPUT_VARIABLE result
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT rc EQUAL 0 OR NOT result STREQUAL expected)
        message(FATAL_ERROR "expected ${expected}, got ${result}")
    endif()
endfunction()
file(WRITE "${asset}" "first")
configure_file("${policy}/xiaotai_product_policy_gen.h" "${src}/xiaotai_product_policy_gen.h" COPYONLY)
configure_file("${policy}/xiaotai_product_config.h" "${src}/xiaotai_product_config.h" COPYONLY)
run("${CMAKE_COMMAND}" -G "${generator}" -S "${src}" -B "${out}" "-Dpolicy=${src}")
check(first)
# No manual reconfiguration. Keep the size identical on purpose.
file(WRITE "${asset}" "other")
check(other)
# A selected product cannot embed an empty file. Missing policy inputs
# must not select an asset implicitly.
file(WRITE "${asset}" "")
execute_process(COMMAND "${CMAKE_COMMAND}" -S "${src}" -B "${out}"
    RESULT_VARIABLE empty OUTPUT_QUIET ERROR_VARIABLE error)
if(empty EQUAL 0 OR NOT error MATCHES "empty local guide")
    message(FATAL_ERROR "empty guide was not rejected")
endif()
file(WRITE "${asset}" "other")
run("${CMAKE_COMMAND}" -S "${src}" -B "${out}" "-Dpolicy=${src}/missing")
check(off)
run("${CMAKE_COMMAND}" -S "${src}" -B "${out}" "-Dpolicy=${src}")
check(other)
file(WRITE "${src}/xiaotai_product_config.h" "#define XIAOTAI_PRODUCT_INTERACTION \"headless-key\"\n#define XIAOTAI_FEATURE_WECHAT 0\n")
check(off)
