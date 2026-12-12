cmake_minimum_required(VERSION 3.24)
project(XiaoTaiDesktop VERSION 0.1.0 LANGUAGES C)

if(APPLE AND CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
    enable_language(OBJC)
elseif(NOT (WIN32 AND MINGW AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND
           CMAKE_SYSTEM_PROCESSOR MATCHES "AMD64|amd64|x86_64"))
    message(FATAL_ERROR "Choose the native macos-arm64 or windows-x64 MinGW preset")
endif()

find_package(SDL3 3.4 REQUIRED CONFIG)
get_filename_component(repo "../../.." ABSOLUTE)
set(product "${repo}/product")
set(desktop "${repo}/platforms/desktop")
include("${product}/third_party/lua/core.cmake")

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
if(APPLE)
    target_sources(xiaotai-desktop PRIVATE "${desktop}/src/macos_permissions.m")
    target_link_libraries(xiaotai-desktop PRIVATE "-framework AVFoundation" "-framework Foundation")
    set_target_properties(xiaotai-desktop PROPERTIES
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in")
    set(desktop_host macos-arm64)
else()
    set(desktop_host windows-x64)
endif()

set(aquarium "${product}/lua_apps/aquarium.lua")
if(APPLE)
    set_source_files_properties("${aquarium}" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    target_sources(xiaotai-desktop PRIVATE "${aquarium}")
else()
    configure_file("${aquarium}" "${CMAKE_CURRENT_BINARY_DIR}/aquarium.lua" COPYONLY)
    add_custom_command(TARGET xiaotai-desktop POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:SDL3::SDL3-shared>"
            "$<TARGET_FILE_DIR:xiaotai-desktop>")
endif()

enable_testing()
add_test(NAME desktop_aquarium_smoke COMMAND xiaotai-desktop --smoke-test)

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
    install(RUNTIME_DEPENDENCY_SET desktop_runtime
        DIRECTORIES "$<TARGET_FILE_DIR:SDL3::SDL3-shared>"
        PRE_EXCLUDE_REGEXES "^(api|ext)-ms-"
        POST_EXCLUDE_REGEXES "/[Ss]ystem32/"
        RUNTIME DESTINATION ".")
    install(FILES "${aquarium}" DESTINATION ".")
endif()
set(CPACK_GENERATOR ZIP)
set(CPACK_PACKAGE_FILE_NAME "XiaoTai-Desktop-v${PROJECT_VERSION}-${desktop_host}")
include(CPack)
