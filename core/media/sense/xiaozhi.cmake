# SPDX-License-Identifier: MIT
# Shared by the Linux assembly and the offline host replay.
set(xt_sense_dir "${CMAKE_CURRENT_LIST_DIR}")
function(xt_add_xiaozhi target model phrase)
    set(override NULL)
    set(words "")
    if(NOT "${phrase}" STREQUAL "")
        if(NOT phrase MATCHES "^[a-zA-Z0-2 ]+$" OR NOT phrase MATCHES "[a-zA-Z]")
            message(FATAL_ERROR "Expected a space-separated pinyin or ARPAbet pronunciation")
        endif()
        set(override "\"${phrase}\"")
    elseif(DEFINED XIAOTAI_WAKE_WORDS)
        foreach(word IN LISTS XIAOTAI_WAKE_WORDS)
            if(NOT word MATCHES "^[a-zA-Z0-2 ]+$")
                message(FATAL_ERROR "Invalid product wake word")
            endif()
            string(APPEND words "\"${word}\",")
        endforeach()
    else()
        message(FATAL_ERROR "Missing wake pronunciation or product list")
    endif()
    set(engine "${xt_sense_dir}/third_party/xiaozhi-wake")
    target_sources(${target} PRIVATE "${model}" "${xt_sense_dir}/wake_xiaozhi.c"
        "${engine}/src/xz_wake.c" "${engine}/src/xz_wake_decoder.c"
        "${engine}/src/xz_wake_fbank.c" "${engine}/src/xz_wake_net.c"
        "${engine}/src/xz_wake_vocab.c")
    target_include_directories(${target} PRIVATE "${engine}/include")
    target_compile_definitions(${target} PRIVATE XT_WAKE_XIAOZHI=1 XZ_WAKE_NO_STDLIB=1
        "XT_WAKE_PHRASE=${override}" "XT_WAKE_WORDS=${words}")
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        # The pinned fixed-point kernels shift signed PCM and requantized
        # values. Require two's-complement wrapping for just these two units.
        set_property(SOURCE "${engine}/src/xz_wake_fbank.c" "${engine}/src/xz_wake_net.c"
            APPEND PROPERTY COMPILE_OPTIONS -fwrapv)
        # Drop the upstream host batch helper and its static 64 KiB scratch.
        target_compile_options(${target} PRIVATE -ffunction-sections -fdata-sections)
    endif()
endfunction()
