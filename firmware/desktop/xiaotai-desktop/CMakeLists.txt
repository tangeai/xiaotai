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
set(beken_assets "${repo}/platforms/beken/runtime/assets")
include("${product}/third_party/lua/core.cmake")
option(XIAOTAI_DESKTOP_THING_CONNECT "Build the desktop Thing Connect and TiRTC ports" OFF)
if(DEFINED ENV{XIAOTAI_DESKTOP_THING_CONNECT})
    set(XIAOTAI_DESKTOP_THING_CONNECT "$ENV{XIAOTAI_DESKTOP_THING_CONNECT}")
endif()
set(XIAOTAI_DESKTOP_TIRTC_DIR "" CACHE PATH "Optional local TiRTC v2.6.3 lib directory for private packaging")
if(NOT XIAOTAI_DESKTOP_TIRTC_DIR AND DEFINED ENV{XIAOTAI_DESKTOP_TIRTC_DIR})
    set(XIAOTAI_DESKTOP_TIRTC_DIR "$ENV{XIAOTAI_DESKTOP_TIRTC_DIR}")
endif()
set(XIAOTAI_DESKTOP_SCRIPT_COMPILER "" CACHE FILEPATH "Optional host-native desktop_script_compiler for cross builds")

add_library(desktop_events STATIC "${product}/src/xiaotai_log.c")
target_include_directories(desktop_events PUBLIC "${product}/include")
# MSYS2 runners may not include Git in the native build shell.
if(DEFINED ENV{GITHUB_SHA} AND "$ENV{GITHUB_SHA}" MATCHES "^[0-9a-f]+$")
    string(SUBSTRING "$ENV{GITHUB_SHA}" 0 12 desktop_commit)
else()
    execute_process(COMMAND git rev-parse --short=12 HEAD WORKING_DIRECTORY "${repo}"
        OUTPUT_VARIABLE desktop_commit OUTPUT_STRIP_TRAILING_WHITESPACE)
endif()
if(NOT desktop_commit)
    set(desktop_commit "unknown")
endif()

add_executable(xiaotai-desktop MACOSX_BUNDLE
    "${desktop}/src/desktop_log_file.c"
    main.c
    "${desktop}/src/desktop_debug.c"
    "${desktop}/src/desktop_clock.c"
    desktop_gfx.c
    "${desktop}/src/desktop_devices.c"
    "${desktop}/src/desktop_preferences.c"
    "${desktop}/src/desktop_ui_logic.c"
    "${product}/src/xiaotai_lua_app.c"
    "${product}/src/xiaotai_script_host.c"
    "${product}/src/xiaotai_script_engine.c"
    "${product}/src/xiaotai_scene2d.c"
    ${xiaotai_lua_core})
target_compile_features(xiaotai-desktop PRIVATE c_std_11)
target_compile_definitions(xiaotai-desktop PRIVATE XIAOTAI_SCRIPT_LUA_ONLY LUAI_MAXCCALLS=24 DESKTOP_VERSION="${PROJECT_VERSION}" DESKTOP_COMMIT="${desktop_commit}")
target_include_directories(xiaotai-desktop PRIVATE
    "${desktop}/include" "${product}/include" "${product}/third_party/lua"
    "${product}/assets/icons/wechat_call")
target_link_libraries(xiaotai-desktop PRIVATE SDL3::SDL3 m)
if(NOT XIAOTAI_DESKTOP_THING_CONNECT)
    target_link_libraries(xiaotai-desktop PRIVATE desktop_events)
endif()
include(SharedPanel.cmake)
if(XIAOTAI_DESKTOP_THING_CONNECT)
    find_package(CURL 7.85 REQUIRED)
    if(WIN32)
        find_package(OpenSSL REQUIRED COMPONENTS Crypto SSL)
    else()
        find_package(OpenSSL REQUIRED COMPONENTS Crypto)
    endif()
    find_path(cjson_include cJSON.h PATH_SUFFIXES cjson REQUIRED)
    find_path(mosquitto_include mosquitto.h REQUIRED)
    find_path(opus_include opus/opus.h REQUIRED)
    find_library(cjson_library cjson REQUIRED)
    find_library(mosquitto_library mosquitto REQUIRED)
    find_library(opus_library opus REQUIRED)
    target_compile_definitions(xiaotai-desktop PRIVATE XIAOTAI_DESKTOP_THING_CONNECT=1)
    target_include_directories(xiaotai-desktop PRIVATE
        "${cjson_include}" "${mosquitto_include}" "${opus_include}"
        "${repo}/platforms/common/include"
        "${repo}/platforms/esp-idf/components/starter_media_common/include"
        "${repo}/platforms/esp-idf/third_party/tirtc/esp32s3/include")
    target_link_libraries(xiaotai-desktop PRIVATE CURL::libcurl OpenSSL::Crypto
        "${cjson_library}" "${mosquitto_library}" "${opus_library}")
    if(WIN32)
        target_link_libraries(xiaotai-desktop PRIVATE OpenSSL::SSL crypt32 ws2_32)
    endif()
    target_sources(xiaotai-desktop PRIVATE
        "${desktop}/src/desktop_network.c"
        "${desktop}/src/desktop_tirtc.c"
        "${desktop}/src/desktop_thing_identity.c"
        "${desktop}/src/desktop_thing_http.c"
        "${desktop}/src/desktop_thing_mqtt.c"
        "${desktop}/src/desktop_thing_session.c"
        "${product}/src/xiaotai_ai_protocol.c"
        "${product}/src/xiaotai_ai_view.c"
        "${product}/src/xiaotai_call_protocol.c"
        "${product}/src/xiaotai_call_state.c"
        "${product}/src/xiaotai_contacts.c"
        "${product}/src/xiaotai_device_ai.c"
        "${product}/src/xiaotai_device_binding.c"
        "${product}/src/xiaotai_device_core.c"
        "${product}/src/xiaotai_media_contract.c"
        "${product}/src/xiaotai_room.c"
        "${product}/src/xiaotai_runtime.c"
        "${product}/src/xiaotai_signal.c")

endif()
if(APPLE)
    target_sources(xiaotai-desktop PRIVATE
        "${desktop}/src/macos_wifi.m"
        "${desktop}/src/macos_permissions.m"
        "${desktop}/src/desktop_text_macos.m")
    target_link_libraries(xiaotai-desktop PRIVATE
        "-framework AVFoundation" "-framework Foundation" "-framework CoreWLAN"
        "-framework CoreText" "-framework CoreGraphics")
    set_target_properties(xiaotai-desktop PROPERTIES
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in")
    set(desktop_host macos-arm64)
else()
    target_sources(xiaotai-desktop PRIVATE "${desktop}/src/desktop_text_win32.c" "${desktop}/src/windows_wifi.c")
    target_link_libraries(xiaotai-desktop PRIVATE gdi32 ws2_32 wlanapi iphlpapi)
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
if(XIAOTAI_DESKTOP_SCRIPT_COMPILER)
    set(script_compiler_cmd "${XIAOTAI_DESKTOP_SCRIPT_COMPILER}")
    set(script_compiler_dep "${XIAOTAI_DESKTOP_SCRIPT_COMPILER}")
else()
    add_executable(desktop_script_compiler "${repo}/tools/firmware/lua_builtin_compiler.c" ${xiaotai_lua_core})
    target_compile_definitions(desktop_script_compiler PRIVATE LUAI_MAXCCALLS=24)
    target_include_directories(desktop_script_compiler PRIVATE "${product}/third_party/lua")
    target_link_libraries(desktop_script_compiler PRIVATE m)
    set(script_compiler_cmd desktop_script_compiler)
    set(script_compiler_dep desktop_script_compiler)
endif()
foreach(role IN ITEMS business render)
    set(chunk "${CMAKE_CURRENT_BINARY_DIR}/aquarium_${role}.luac")
    set(aquarium_${role}_chunk "${chunk}")
    add_custom_command(OUTPUT "${chunk}"
        COMMAND ${script_compiler_cmd} "${aquarium_${role}}" "${chunk}"
        DEPENDS ${script_compiler_dep} "${aquarium_${role}}"
        VERBATIM)
endforeach()
set(sprite_generator "${product}/lua_apps/aquarium_sprite_pack.py")
set(sprite_pack "${CMAKE_CURRENT_BINARY_DIR}/aquarium_sprites.bin")
add_custom_command(OUTPUT "${sprite_pack}"
    COMMAND "${Python3_EXECUTABLE}" "${sprite_generator}" --raw "${sprite_pack}"
    DEPENDS "${sprite_generator}" VERBATIM)
set(aquarium_header "${CMAKE_CURRENT_BINARY_DIR}/aquarium_assets.h")
add_custom_command(OUTPUT "${aquarium_header}"
    COMMAND "${CMAKE_COMMAND}" "-Doutput=${aquarium_header}" "-Dpackage=${aquarium}"
        "-Dsprites=${sprite_pack}" "-Dbusiness=${aquarium_business_chunk}" "-Drender=${aquarium_render_chunk}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/EmbedAquarium.cmake"
    DEPENDS "${sprite_pack}" "${aquarium}" "${aquarium_business_chunk}" "${aquarium_render_chunk}" EmbedAquarium.cmake
    VERBATIM)
target_sources(xiaotai-desktop PRIVATE "${aquarium_header}")
target_include_directories(xiaotai-desktop PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
if(WIN32 AND NOT CMAKE_CROSSCOMPILING)
    add_custom_command(TARGET xiaotai-desktop POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:SDL3::SDL3-shared>"
            "$<TARGET_FILE_DIR:xiaotai-desktop>")
endif()

set(prompt_header "${CMAKE_CURRENT_BINARY_DIR}/desktop_prompts.h")
file(WRITE "${prompt_header}" "#include <stdint.h>\n")
foreach(voice IN ITEMS female male)
    set(wav "${product}/assets/audio/prompts/ai_ack_${voice}_8k.wav")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${wav}")
    file(READ "${wav}" pcm HEX)
    string(REGEX REPLACE "(..)" "0x\\1," data "${pcm}")
    file(APPEND "${prompt_header}" "static const uint8_t ack_${voice}[] = {\n${data}\n};\n")
endforeach()

enable_testing()
add_executable(desktop_log_test tests/test_log.c "${desktop}/src/desktop_log_file.c")
target_include_directories(desktop_log_test PRIVATE "${desktop}/include")
target_link_libraries(desktop_log_test PRIVATE SDL3::SDL3)
add_test(NAME desktop_log_test COMMAND desktop_log_test "${CMAKE_CURRENT_BINARY_DIR}/log-test")

add_test(NAME desktop_board_panel_test COMMAND desktop_board_panel_test)
add_test(NAME desktop_prompt_test COMMAND xiaotai-desktop --prompt-test)
set_tests_properties(desktop_prompt_test PROPERTIES ENVIRONMENT "SDL_AUDIO_DRIVER=dummy")
add_test(NAME desktop_ui_test COMMAND xiaotai-desktop --ui-test)
add_test(NAME desktop_aquarium_smoke COMMAND xiaotai-desktop --smoke-test)
add_test(NAME desktop_aquarium_save COMMAND xiaotai-desktop --save-test)
add_test(NAME desktop_aquarium_restart
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_restart.py"
        "$<TARGET_FILE:xiaotai-desktop>")

if(XIAOTAI_DESKTOP_THING_CONNECT)
    add_executable(desktop_thing_test tests/test_thing_session.c tests/test_tirtc.c "${desktop}/src/desktop_debug.c"
        "${desktop}/src/desktop_ui_logic.c"
        "${desktop}/src/desktop_thing_session.c"
        "${desktop}/src/desktop_network.c"
        "${product}/src/xiaotai_ai_protocol.c"
        "${product}/src/xiaotai_ai_view.c"
        "${product}/src/xiaotai_call_protocol.c"
        "${product}/src/xiaotai_call_state.c"
        "${product}/src/xiaotai_contacts.c"
        "${product}/src/xiaotai_device_ai.c"
        "${product}/src/xiaotai_device_binding.c"
        "${product}/src/xiaotai_device_core.c"
        "${product}/src/xiaotai_media_contract.c"
        "${product}/src/xiaotai_room.c"
        "${product}/src/xiaotai_runtime.c"
        "${product}/src/xiaotai_signal.c")
    target_compile_features(desktop_thing_test PRIVATE c_std_11)
    target_include_directories(desktop_thing_test PRIVATE "${desktop}/include" "${product}/include"
        "${repo}/platforms/common/include" "${cjson_include}" "${mosquitto_include}" "${opus_include}"
        "${repo}/platforms/esp-idf/components/starter_media_common/include"
        "${repo}/platforms/esp-idf/third_party/tirtc/esp32s3/include")
    target_link_libraries(desktop_thing_test PRIVATE SDL3::SDL3 CURL::libcurl OpenSSL::Crypto
        "${cjson_library}" "${mosquitto_library}" "${opus_library}")
    if(WIN32)
        target_link_libraries(desktop_thing_test PRIVATE OpenSSL::SSL crypt32 ws2_32)
    endif()
    enable_language(CXX)
    find_package(PkgConfig REQUIRED)
    if(APPLE)
        add_library(desktop_video STATIC "${desktop}/src/desktop_video.m")
        target_include_directories(desktop_video PUBLIC "${desktop}/include")
        target_compile_options(desktop_video PRIVATE -fobjc-arc)
        target_link_libraries(desktop_video PUBLIC desktop_events SDL3::SDL3 "-framework Foundation"
            "-framework AVFoundation" "-framework VideoToolbox" "-framework CoreMedia"
            "-framework CoreGraphics" "-framework CoreVideo" "-framework ImageIO")
        add_executable(desktop_video_test tests/test_video.m)
        target_compile_options(desktop_video_test PRIVATE -fobjc-arc)
        target_link_libraries(desktop_video_test PRIVATE desktop_video)
        add_test(NAME desktop_video_test COMMAND desktop_video_test)
        target_sources(desktop_thing_test PRIVATE tests/test_camera_adapter.m)
        set_source_files_properties(tests/test_camera_adapter.m PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    elseif(WIN32)
        pkg_check_modules(OPENH264 REQUIRED IMPORTED_TARGET openh264)
        pkg_check_modules(TURBOJPEG REQUIRED IMPORTED_TARGET libturbojpeg)
        add_library(desktop_video STATIC "${desktop}/src/desktop_video_win32.cc")
        target_include_directories(desktop_video PUBLIC "${desktop}/include")
        target_compile_features(desktop_video PUBLIC cxx_std_17)
        target_link_libraries(desktop_video PUBLIC desktop_events SDL3::SDL3 PkgConfig::OPENH264 PkgConfig::TURBOJPEG)
        target_sources(desktop_thing_test PRIVATE tests/test_camera_adapter_win32.cc)
        pkg_get_variable(video_prefix openh264 prefix)
        install(FILES "${video_prefix}/share/licenses/openh264/LICENSE"
            DESTINATION licenses RENAME OpenH264.txt)
        install(DIRECTORY "${video_prefix}/share/licenses/libjpeg-turbo/"
            DESTINATION licenses/libjpeg-turbo)
    endif()
    foreach(target xiaotai-desktop desktop_thing_test)
        target_compile_definitions(${target} PRIVATE XIAOTAI_DESKTOP_VIDEO=1)
        target_link_libraries(${target} PRIVATE desktop_video)
    endforeach()

    if(APPLE)
        set(apm_root "${repo}/.local/desktop-webrtc/native" CACHE PATH "Static WebRTC APM prefix")
        set(ENV{PKG_CONFIG_PATH} "${apm_root}/lib/pkgconfig:$ENV{PKG_CONFIG_PATH}")
        install(DIRECTORY "${apm_root}/share/licenses/" DESTINATION licenses)
    endif()
    pkg_check_modules(APM REQUIRED IMPORTED_TARGET webrtc-audio-processing-1=1.3)
    if(WIN32)
        pkg_get_variable(apm_prefix webrtc-audio-processing-1 prefix)
        install(FILES "${apm_prefix}/share/licenses/webrtc-audio-processing-1/COPYING"
            DESTINATION licenses RENAME WebRTC-APM.txt)
    endif()
    add_library(desktop_aec STATIC "${desktop}/src/desktop_aec.cc")
    target_compile_features(desktop_aec PRIVATE cxx_std_17)
    target_compile_definitions(desktop_aec PUBLIC XIAOTAI_DESKTOP_AEC=1)
    target_link_libraries(desktop_aec PRIVATE PkgConfig::APM)
    add_executable(desktop_aec_test tests/test_desktop_aec.c)
    target_include_directories(desktop_aec_test PRIVATE "${desktop}/src")
    add_test(NAME desktop_aec_test COMMAND desktop_aec_test)
    foreach(target xiaotai-desktop desktop_thing_test desktop_aec_test)
        target_link_libraries(${target} PRIVATE desktop_aec)
    endforeach()
    add_executable(desktop_identity_test "${repo}/tools/tests/test_desktop_identity.c"
        "${desktop}/src/desktop_thing_identity.c")
    target_include_directories(desktop_identity_test PRIVATE "${desktop}/include" "${cjson_include}")
    target_link_libraries(desktop_identity_test PRIVATE OpenSSL::Crypto "${cjson_library}")
    add_test(NAME desktop_identity_test COMMAND "${Python3_EXECUTABLE}"
        "${repo}/tools/tests/test_desktop_identity.py" --binary "$<TARGET_FILE:desktop_identity_test>")
    add_executable(desktop_console_test tests/test_console.c "${desktop}/src/desktop_log_file.c" "${desktop}/src/desktop_debug.c" "${product}/src/xiaotai_contacts.c")
    target_compile_definitions(desktop_console_test PRIVATE XIAOTAI_DESKTOP_THING_CONNECT=1)
    target_include_directories(desktop_console_test PRIVATE "${desktop}/include" "${product}/include"
        "${repo}/platforms/common/include" "${cjson_include}")
    target_link_libraries(desktop_console_test PRIVATE desktop_events SDL3::SDL3 "${cjson_library}")
    add_test(NAME desktop_console_test COMMAND desktop_console_test)
    add_test(NAME desktop_thing_session_test COMMAND desktop_thing_test)
    add_test(NAME desktop_tirtc_test COMMAND desktop_thing_test --rtc)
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
if(XIAOTAI_DESKTOP_THING_CONNECT)
    get_filename_component(opus_real "${opus_library}" REALPATH)
    get_filename_component(opus_prefix "${opus_real}/../.." ABSOLUTE)
    get_filename_component(cjson_real "${cjson_library}" REALPATH)
    get_filename_component(cjson_prefix "${cjson_real}/../.." ABSOLUTE)
    get_filename_component(mosq_real "${mosquitto_library}" REALPATH)
    get_filename_component(mosq_prefix "${mosq_real}/../.." ABSOLUTE)
    get_filename_component(ssl_real "${OPENSSL_CRYPTO_LIBRARY}" REALPATH)
    get_filename_component(ssl_prefix "${ssl_real}/../.." ABSOLUTE)
    find_file(desktop_opus_license NAMES COPYING LICENSE LICENSE.txt
        HINTS "${opus_prefix}" "${opus_prefix}/share/licenses/opus" "${sdl_prefix}/share/licenses/opus" NO_DEFAULT_PATH)
    find_file(desktop_cjson_license NAMES LICENSE LICENSE.txt
        HINTS "${cjson_prefix}" "${cjson_prefix}/share/licenses/cjson" "${sdl_prefix}/share/licenses/cjson" NO_DEFAULT_PATH)
    find_file(desktop_mosq_license NAMES LICENSE.txt LICENSE
        HINTS "${mosq_prefix}" "${mosq_prefix}/share/licenses/mosquitto" "${sdl_prefix}/share/licenses/mosquitto" NO_DEFAULT_PATH)
    find_file(desktop_openssl_license NAMES LICENSE.txt LICENSE
        HINTS "${ssl_prefix}" "${ssl_prefix}/share/licenses/openssl" "${sdl_prefix}/share/licenses/openssl" NO_DEFAULT_PATH)
    if(desktop_opus_license)
        install(FILES "${desktop_opus_license}" DESTINATION licenses RENAME Opus.txt)
    endif()
    if(desktop_cjson_license)
        install(FILES "${desktop_cjson_license}" DESTINATION licenses RENAME cJSON.txt)
    endif()
    if(desktop_mosq_license)
        install(FILES "${desktop_mosq_license}" DESTINATION licenses RENAME Mosquitto.txt)
    endif()
    if(desktop_openssl_license)
        install(FILES "${desktop_openssl_license}" DESTINATION licenses RENAME OpenSSL.txt)
    endif()
endif()
if(APPLE)
    install(TARGETS xiaotai-desktop BUNDLE DESTINATION ".")
    if(XIAOTAI_DESKTOP_TIRTC_DIR)
        install(FILES
            "${XIAOTAI_DESKTOP_TIRTC_DIR}/libTiRTC.dylib"
            "${XIAOTAI_DESKTOP_TIRTC_DIR}/libtgrtc.dylib"
            DESTINATION "xiaotai-desktop.app/Contents/Resources/tirtc")
    endif()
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
    if(XIAOTAI_DESKTOP_TIRTC_DIR)
        install(FILES
            "${XIAOTAI_DESKTOP_TIRTC_DIR}/libTiRTC.dll"
            "${XIAOTAI_DESKTOP_TIRTC_DIR}/webrtc.dll"
            DESTINATION "tirtc")
    endif()
    if(NOT CMAKE_CROSSCOMPILING)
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
endif()
set(XIAOTAI_DESKTOP_VERSION_SUFFIX "" CACHE STRING "Optional package filename version suffix")
set(CPACK_GENERATOR ZIP)
set(CPACK_PACKAGE_FILE_NAME "XiaoTai-Desktop-v${PROJECT_VERSION}${XIAOTAI_DESKTOP_VERSION_SUFFIX}-${desktop_host}")
include(CPack)

# Never use a production identity or network for command/restart tests.
if(NOT XIAOTAI_DESKTOP_THING_CONNECT)
    add_test(NAME desktop_commands_test
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_commands.py"
            "$<TARGET_FILE:xiaotai-desktop>")
    set_tests_properties(desktop_commands_test PROPERTIES TIMEOUT 45)
endif()
