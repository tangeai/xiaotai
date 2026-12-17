# SPDX-License-Identifier: MIT
# TiRTC backend (L3): xiaotai/rtc_tirtc.h over the official TiRTC package. The
# only directory whose sources include TiRTC headers.
#
# ESP-IDF: built only when the product asks for it (XIAOTAI_TIRTC_DIR, see
# README.md). The folder holds the official files of one sources.json entry
# (python3 tools/tirtc_sources.py fetch <id>); every file is checked against
# the manifest's SHA-256 and the ESP-IDF version and chip against the entry,
# so a modified, repacked or mismatched archive never links.
# Host: the backend over a thin fake of the package (tests/fake), tests only.
if(ESP_PLATFORM)
    set(tirtc_root "${CMAKE_CURRENT_LIST_DIR}")
    set(tirtc_requires freertos esp_system esp_timer heap lwip mbedtls pthread)
    if(CMAKE_BUILD_EARLY_EXPANSION)
        # ESP-IDF only collects the requirements here.
        idf_component_register(INCLUDE_DIRS "${tirtc_root}/include" REQUIRES xiaotai_port xiaotai_rtc
                               PRIV_REQUIRES ${tirtc_requires})
        return()
    endif()
    if(NOT XIAOTAI_TIRTC_DIR OR NOT XIAOTAI_TIRTC_PACKAGE)
        message(FATAL_ERROR "xiaotai_rtc_tirtc: set XIAOTAI_TIRTC_DIR and XIAOTAI_TIRTC_PACKAGE (net/rtc/tirtc/README.md)")
    endif()
    file(READ "${tirtc_root}/../sources.json" manifest)
    string(JSON count LENGTH "${manifest}" components)
    math(EXPR last "${count} - 1")
    set(entry)
    foreach(i RANGE ${last})
        string(JSON id GET "${manifest}" components ${i} id)
        if(id STREQUAL XIAOTAI_TIRTC_PACKAGE)
            string(JSON entry GET "${manifest}" components ${i})
        endif()
    endforeach()
    if(NOT entry)
        message(FATAL_ERROR "xiaotai_rtc_tirtc: ${XIAOTAI_TIRTC_PACKAGE} is not a component entry of net/rtc/sources.json")
    endif()
    string(JSON chip GET "${entry}" chip)
    if(NOT chip STREQUAL IDF_TARGET)
        message(FATAL_ERROR "xiaotai_rtc_tirtc: ${XIAOTAI_TIRTC_PACKAGE} is for ${chip}, the build is ${IDF_TARGET}")
    endif()
    set(idf "${IDF_VERSION_MAJOR}.${IDF_VERSION_MINOR}.${IDF_VERSION_PATCH}")
    string(JSON idf_list GET "${entry}" idf_versions)
    string(FIND "${idf_list}" "\"${idf}\"" found)
    if(found LESS 0)
        message(FATAL_ERROR "xiaotai_rtc_tirtc: ${XIAOTAI_TIRTC_PACKAGE} lists ESP-IDF ${idf_list}, the build is ${idf}")
    endif()
    string(JSON files GET "${entry}" files)
    string(JSON nfiles LENGTH "${files}")
    math(EXPR lastfile "${nfiles} - 1")
    foreach(i RANGE ${lastfile})
        string(JSON name MEMBER "${files}" ${i})
        string(JSON want GET "${files}" "${name}" sha256)
        set(path "${XIAOTAI_TIRTC_DIR}/${name}")
        if(NOT EXISTS "${path}")
            message(FATAL_ERROR "xiaotai_rtc_tirtc: ${name} missing in XIAOTAI_TIRTC_DIR")
        endif()
        file(SHA256 "${path}" got)
        if(NOT got STREQUAL want)
            message(FATAL_ERROR "xiaotai_rtc_tirtc: ${name} SHA-256 ${got} is not the official ${want}")
        endif()
    endforeach()
    string(JSON want_hz GET "${entry}" abi freertos_hz)
    string(JSON want_libc GET "${entry}" libc)
    if(NOT CONFIG_FREERTOS_HZ EQUAL want_hz)
        message(FATAL_ERROR "xiaotai_rtc_tirtc: the archive runs at a ${want_hz} Hz tick, CONFIG_FREERTOS_HZ is ${CONFIG_FREERTOS_HZ}")
    endif()
    if(want_libc STREQUAL "newlib" AND NOT CONFIG_LIBC_NEWLIB)
        message(FATAL_ERROR "xiaotai_rtc_tirtc: the archive is built for newlib; set CONFIG_LIBC_NEWLIB")
    endif()
    if(want_libc STREQUAL "picolibc" AND NOT CONFIG_LIBC_PICOLIBC)
        message(FATAL_ERROR "xiaotai_rtc_tirtc: the archive is built for picolibc; set CONFIG_LIBC_PICOLIBC")
    endif()
    string(JSON version GET "${entry}" version)
    set(abi)
    foreach(field static_semaphore static_task tick time semaphore_alignment)
        string(JSON value GET "${entry}" abi ${field})
        string(TOUPPER "${field}" upper)
        list(APPEND abi "XIAOTAI_TIRTC_ABI_${upper}=${value}")
    endforeach()
    idf_component_register(SRCS "${tirtc_root}/src/rtc_tirtc.c" "${tirtc_root}/esp/tirtc_abi.c"
                           INCLUDE_DIRS "${tirtc_root}/include"
                           PRIV_INCLUDE_DIRS "${XIAOTAI_TIRTC_DIR}/include"
                           REQUIRES xiaotai_port xiaotai_rtc
                           PRIV_REQUIRES ${tirtc_requires})
    target_compile_definitions(${COMPONENT_LIB} PRIVATE ${abi})
    add_prebuilt_library(xiaotai_tirtc_archive "${XIAOTAI_TIRTC_DIR}/lib/libTiRTC.a"
                         REQUIRES ${tirtc_requires})
    target_link_libraries(${COMPONENT_LIB} INTERFACE xiaotai_tirtc_archive)
    message(STATUS "TiRTC ${version}: ${XIAOTAI_TIRTC_PACKAGE}, ${nfiles} official files verified")
    return()
endif()

if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
