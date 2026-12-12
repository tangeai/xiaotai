cmake_minimum_required(VERSION 3.24)
project(XiaoTaiDesktop VERSION 0.1.0 LANGUAGES C)

if(APPLE AND CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
    enable_language(OBJC)
elseif(NOT (WIN32 AND MINGW AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND
           CMAKE_SYSTEM_PROCESSOR MATCHES "AMD64|amd64|x86_64"))
    message(FATAL_ERROR "Choose the native macos-arm64 or windows-x64 MinGW preset")
endif()

find_package(SDL3 3.4 REQUIRED CONFIG)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(repo "../../.." ABSOLUTE)
set(product "${repo}/product")
set(desktop "${repo}/platforms/desktop")
include("${product}/third_party/lua/core.cmake")
option(XIAOTAI_DESKTOP_THING_CONNECT "Build the desktop Thing Connect and TiRTC ports" OFF)
if(DEFINED ENV{XIAOTAI_DESKTOP_THING_CONNECT})
    set(XIAOTAI_DESKTOP_THING_CONNECT "$ENV{XIAOTAI_DESKTOP_THING_CONNECT}")
endif()

add_executable(xiaotai-desktop MACOSX_BUNDLE
    main.c
    "${desktop}/src/desktop_devices.c"
    "${product}/src/xiaotai_lua_app.c"
    "${product}/src/xiaotai_script_host.c"
    "${product}/src/xiaotai_script_engine.c"
    "${product}/src/xiaotai_scene2d.c"
    ${xiaotai_lua_core})
target_compile_features(xiaotai-desktop PRIVATE c_std_11)
target_compile_definitions(xiaotai-desktop PRIVATE XIAOTAI_SCRIPT_LUA_ONLY LUAI_MAXCCALLS=24)
target_include_directories(xiaotai-desktop PRIVATE
    "${desktop}/include" "${product}/include" "${product}/third_party/lua")
target_link_libraries(xiaotai-desktop PRIVATE SDL3::SDL3 m)
if(XIAOTAI_DESKTOP_THING_CONNECT)
    find_package(CURL 7.85 REQUIRED)
    find_package(OpenSSL REQUIRED COMPONENTS Crypto)
    find_path(cjson_include cJSON.h PATH_SUFFIXES cjson REQUIRED)
    find_path(mosquitto_include mosquitto.h REQUIRED)
    find_library(cjson_library cjson REQUIRED)
    find_library(mosquitto_library mosquitto REQUIRED)
    target_compile_definitions(xiaotai-desktop PRIVATE XIAOTAI_DESKTOP_THING_CONNECT=1)
    target_include_directories(xiaotai-desktop PRIVATE "${cjson_include}" "${mosquitto_include}"
        "${repo}/platforms/common/include"
        "${repo}/platforms/esp-idf/third_party/tirtc/esp32s3/include")
    target_link_libraries(xiaotai-desktop PRIVATE CURL::libcurl OpenSSL::Crypto
        "${cjson_library}" "${mosquitto_library}")
    target_sources(xiaotai-desktop PRIVATE
        "${desktop}/src/desktop_network.c"
        "${desktop}/src/desktop_tirtc.c"
        "${desktop}/src/desktop_thing_identity.c"
        "${desktop}/src/desktop_thing_http.c"
        "${desktop}/src/desktop_thing_mqtt.c"
        "${desktop}/src/desktop_thing_session.c"
        "${product}/src/xiaotai_call_protocol.c"
        "${product}/src/xiaotai_call_state.c"
        "${product}/src/xiaotai_device_binding.c"
        "${product}/src/xiaotai_device_core.c"
        "${product}/src/xiaotai_media_contract.c"
        "${product}/src/xiaotai_runtime.c"
        "${product}/src/xiaotai_signal.c")
    if(APPLE)
        target_sources(xiaotai-desktop PRIVATE "${desktop}/src/macos_thing_identity.c")
        target_link_libraries(xiaotai-desktop PRIVATE "-framework Security")
    else()
        target_sources(xiaotai-desktop PRIVATE "${desktop}/src/windows_thing_identity.c")
        target_link_libraries(xiaotai-desktop PRIVATE crypt32)
    endif()
endif()
if(APPLE)
    target_sources(xiaotai-desktop PRIVATE "${desktop}/src/macos_permissions.m")
    target_link_libraries(xiaotai-desktop PRIVATE "-framework AVFoundation" "-framework Foundation")
    set_target_properties(xiaotai-desktop PROPERTIES
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in")
    set(desktop_host macos-arm64)
else()
    set(desktop_host windows-x64)
endif()

set(aquarium_source "${product}/lua_apps/aquarium_checkpoint.lua")
set(aquarium_packager "${repo}/tools/firmware/aquarium_checkpoint_package.py")
set(aquarium "${CMAKE_CURRENT_BINARY_DIR}/aquarium_checkpoint.xsa")
set(aquarium_business "${CMAKE_CURRENT_BINARY_DIR}/aquarium_business.lua")
set(aquarium_render "${CMAKE_CURRENT_BINARY_DIR}/aquarium_render.lua")
add_custom_command(OUTPUT "${aquarium}" "${aquarium_business}" "${aquarium_render}"
    COMMAND "${Python3_EXECUTABLE}" "${aquarium_packager}" "${aquarium_source}" "${aquarium}"
            --business "${aquarium_business}" --render "${aquarium_render}"
    DEPENDS "${aquarium_source}" "${aquarium_packager}" "${repo}/tools/script_package.py"
            "${repo}/tools/lua_app.py"
    VERBATIM)
add_executable(desktop_script_compiler "${repo}/tools/firmware/lua_builtin_compiler.c" ${xiaotai_lua_core})
target_compile_definitions(desktop_script_compiler PRIVATE LUAI_MAXCCALLS=24)
target_include_directories(desktop_script_compiler PRIVATE "${product}/third_party/lua")
target_link_libraries(desktop_script_compiler PRIVATE m)
foreach(role IN ITEMS business render)
    set(chunk "${CMAKE_CURRENT_BINARY_DIR}/aquarium_${role}.luac")
    set(aquarium_${role}_chunk "${chunk}")
    add_custom_command(OUTPUT "${chunk}"
        COMMAND desktop_script_compiler "${aquarium_${role}}" "${chunk}"
        DEPENDS desktop_script_compiler "${aquarium_${role}}"
        VERBATIM)
endforeach()
set(aquarium_header "${CMAKE_CURRENT_BINARY_DIR}/aquarium_assets.h")
add_custom_command(OUTPUT "${aquarium_header}"
    COMMAND "${CMAKE_COMMAND}" "-Doutput=${aquarium_header}" "-Dpackage=${aquarium}"
        "-Dbusiness=${aquarium_business_chunk}" "-Drender=${aquarium_render_chunk}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/EmbedAquarium.cmake"
    DEPENDS "${aquarium}" "${aquarium_business_chunk}" "${aquarium_render_chunk}" EmbedAquarium.cmake
    VERBATIM)
target_sources(xiaotai-desktop PRIVATE "${aquarium_header}")
target_include_directories(xiaotai-desktop PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
if(WIN32)
    add_custom_command(TARGET xiaotai-desktop POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:SDL3::SDL3-shared>"
            "$<TARGET_FILE_DIR:xiaotai-desktop>")
endif()

enable_testing()
add_test(NAME desktop_aquarium_smoke COMMAND xiaotai-desktop --smoke-test)
add_test(NAME desktop_aquarium_save COMMAND xiaotai-desktop --save-test)
add_test(NAME desktop_aquarium_restart
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_restart.py"
        "$<TARGET_FILE:xiaotai-desktop>")

if(XIAOTAI_DESKTOP_THING_CONNECT)
    set(thing_test_core
        "${product}/src/xiaotai_call_state.c"
        "${product}/src/xiaotai_device_binding.c"
        "${product}/src/xiaotai_device_core.c"
        "${product}/src/xiaotai_runtime.c"
        "${product}/src/xiaotai_signal.c")
    add_executable(desktop_thing_session_test tests/test_thing_session.c
        "${desktop}/src/desktop_thing_session.c" "${desktop}/src/desktop_network.c" ${thing_test_core})
    target_include_directories(desktop_thing_session_test PRIVATE "${mosquitto_include}")
    target_link_libraries(desktop_thing_session_test PRIVATE CURL::libcurl "${mosquitto_library}")
    add_executable(desktop_tirtc_test tests/test_tirtc.c
        "${product}/src/xiaotai_media_contract.c" ${thing_test_core})
    foreach(test_target IN ITEMS desktop_thing_session_test desktop_tirtc_test)
        target_compile_features(${test_target} PRIVATE c_std_11)
        target_include_directories(${test_target} PRIVATE "${desktop}/include" "${product}/include"
            "${repo}/platforms/common/include" "${cjson_include}"
            "${repo}/platforms/esp-idf/third_party/tirtc/esp32s3/include")
        target_link_libraries(${test_target} PRIVATE SDL3::SDL3 OpenSSL::Crypto "${cjson_library}")
        add_test(NAME ${test_target} COMMAND ${test_target})
    endforeach()
endif()

get_filename_component(sdl_cmake_dir "${SDL3_DIR}" REALPATH)
get_filename_component(sdl_prefix "${sdl_cmake_dir}/../../.." ABSOLUTE)
find_file(desktop_sdl_license LICENSE.txt HINTS "${sdl_prefix}/share/licenses/SDL3"
    "${sdl_prefix}/share/licenses/sdl3" "${sdl_prefix}" NO_DEFAULT_PATH)
if(desktop_sdl_license)
    install(FILES "${desktop_sdl_license}" DESTINATION licenses RENAME SDL3.txt)
else()
    install(CODE [[message(FATAL_ERROR "SDL3 license is required for desktop packaging")]])
endif()
install(FILES "${repo}/LICENSE" DESTINATION licenses RENAME XiaoTai.txt)
install(FILES "${product}/third_party/lua/LICENSE" DESTINATION licenses RENAME Lua.txt)
if(APPLE)
    install(TARGETS xiaotai-desktop BUNDLE DESTINATION ".")
    install(CODE [[
        include(BundleUtilities)
        set(bundle "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/xiaotai-desktop.app")
        fixup_bundle("${bundle}" "" "")
        file(GLOB bundled_libraries "${bundle}/Contents/Frameworks/*.dylib")
        foreach(library IN LISTS bundled_libraries)
            execute_process(COMMAND /usr/bin/codesign --force --sign - "${library}" COMMAND_ERROR_IS_FATAL ANY)
        endforeach()
        execute_process(COMMAND /usr/bin/codesign --force --sign - "${bundle}" COMMAND_ERROR_IS_FATAL ANY)
        execute_process(COMMAND /usr/bin/codesign --verify --strict --deep "${bundle}" COMMAND_ERROR_IS_FATAL ANY)
    ]])
else()
    install(TARGETS xiaotai-desktop RUNTIME_DEPENDENCY_SET desktop_runtime RUNTIME DESTINATION ".")
    install(CODE [[
        if(POLICY CMP0207)
            cmake_policy(SET CMP0207 NEW)
        endif()
    ]])
    install(RUNTIME_DEPENDENCY_SET desktop_runtime
        DIRECTORIES "$<TARGET_FILE_DIR:SDL3::SDL3-shared>"
        PRE_EXCLUDE_REGEXES "^(api|ext)-ms-"
        POST_EXCLUDE_REGEXES [=[[/\\][Ss][Yy][Ss][Tt][Ee][Mm]32[/\\]]=] [=[[/\\][Ww][Ii][Nn][Ss][Xx][Ss][/\\]]=]
        RUNTIME DESTINATION ".")
endif()
set(CPACK_GENERATOR ZIP)
set(CPACK_PACKAGE_FILE_NAME "XiaoTai-Desktop-v${PROJECT_VERSION}-${desktop_host}")
include(CPack)
