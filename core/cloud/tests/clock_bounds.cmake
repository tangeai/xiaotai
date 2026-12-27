# SPDX-License-Identifier: MIT
# Compile the real worker so platform builds that bypass the generic CMake
# validation still reject invalid literals.
list(TRANSFORM INCLUDES PREPEND "-I")
function(check_clock key value valid)
    execute_process(COMMAND "${CC}" -std=gnu11 -fsyntax-only ${INCLUDES}
        "-D${key}=\"${value}\"" "${CMAKE_CURRENT_LIST_DIR}/../assembly/online.c"
        RESULT_VARIABLE result ERROR_VARIABLE diagnostic)
    if(valid AND NOT result EQUAL 0)
        message(FATAL_ERROR "${diagnostic}")
    elseif(NOT valid AND (result EQUAL 0 OR NOT diagnostic MATCHES "${key}"))
        message(FATAL_ERROR "Expected a diagnostic for ${key}: ${diagnostic}")
    endif()
endfunction()

string(REPEAT "a" 63 longest)
foreach(key XIAOTAI_LIVE_NTP_PRIMARY XIAOTAI_LIVE_NTP_SECONDARY XIAOTAI_LIVE_TIMEZONE)
    check_clock(${key} "${longest}" TRUE)
    check_clock(${key} "${longest}a" FALSE)
endforeach()
check_clock(XIAOTAI_LIVE_NTP_PRIMARY "" FALSE)
check_clock(XIAOTAI_LIVE_NTP_SECONDARY "" FALSE)
check_clock(XIAOTAI_LIVE_TIMEZONE "" TRUE)
