if(NOT DEFINED XIAOTAI_STARTER_PRODUCT_ASSET_DIR)
    message(FATAL_ERROR "XIAOTAI_STARTER_PRODUCT_ASSET_DIR must name the selected product asset bundle")
endif()

set(product_assets
    "rings/kids_watch_outgoing_tiny.wav"
    "rings/kids_watch_incoming_tiny.wav"
    "prompts/ai_ack_female_8k.wav"
    "prompts/ai_ack_male_8k.wav"
)
foreach(asset IN LISTS product_assets)
    if(NOT EXISTS "${XIAOTAI_STARTER_PRODUCT_ASSET_DIR}/${asset}")
        message(FATAL_ERROR "starter_product asset missing: ${asset}")
    endif()
endforeach()

file(READ "${XIAOTAI_REPO_ROOT}/product/interaction/profiles.json" product_profiles)
string(JSON XIAOTAI_STARTER_PRODUCT_FONT_SIZE ERROR_VARIABLE font_error
    GET "${product_profiles}" layouts "${XIAOTAI_STARTER_PRODUCT_LAYOUT_PROFILE}" font_size_px)
if(font_error OR NOT XIAOTAI_STARTER_PRODUCT_FONT_SIZE MATCHES "^(0|16|18|24|26)$")
    message(FATAL_ERROR "Select product font size 0 (none), 18/16 (compact) or 26/24 (large)")
endif()
# Legacy 2.x LVGL 8.3 starter_product retains 16/24 px font tables; map 3.0 18/26 px sizes back.
if(XIAOTAI_STARTER_PRODUCT_FONT_SIZE EQUAL 18)
    set(XIAOTAI_STARTER_PRODUCT_FONT_SIZE 16)
elseif(XIAOTAI_STARTER_PRODUCT_FONT_SIZE EQUAL 26)
    set(XIAOTAI_STARTER_PRODUCT_FONT_SIZE 24)
endif()

if(XIAOTAI_STARTER_PRODUCT_FONT_SIZE GREATER 0)
    set(product_font_source "${CMAKE_CURRENT_LIST_DIR}/src/ui_font_cn_${XIAOTAI_STARTER_PRODUCT_FONT_SIZE}.c")
endif()

idf_component_register(
    SRCS
        "${CMAKE_CURRENT_LIST_DIR}/src/starter_product.c"
        ${product_font_source}
        ${XIAOTAI_STARTER_PRODUCT_EXTRA_SRCS}
    INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
    PRIV_INCLUDE_DIRS "${XIAOTAI_REPO_ROOT}/product/assets/icons/wechat_call"
        "${XIAOTAI_REPO_ROOT}/platforms/common/include"
        ${XIAOTAI_STARTER_PRODUCT_EXTRA_PRIV_INCLUDE_DIRS}
    PRIV_REQUIRES starter_ota esp_driver_i2s mbedtls
    REQUIRES
        esp_driver_gpio esp_driver_i2c esp_driver_spi esp_lcd nvs_flash
        platform_client runtime_config starter_media starter_runtime starter_voice wifi_manager
        esp_lvgl_port esp_lcd_touch_ft5x06 lvgl esp_app_format
        ${XIAOTAI_STARTER_PRODUCT_EXTRA_REQUIRES}
)

if(CONFIG_STARTER_AQUARIUM_LUA_ONLY)
    target_sources(${COMPONENT_LIB} PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/src/starter_aquarium_save.c")
endif()

if(CONFIG_STARTER_LUA_APP)
    set(lua_dir "${XIAOTAI_REPO_ROOT}/product/third_party/lua")
    include("${lua_dir}/core.cmake")
    target_sources(${COMPONENT_LIB} PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/src/starter_script_app.c"
        "${XIAOTAI_REPO_ROOT}/product/src/xiaotai_lua_app.c"
        "${XIAOTAI_REPO_ROOT}/product/src/xiaotai_script_host.c"
        ${xiaotai_lua_core})
    target_include_directories(${COMPONENT_LIB} PRIVATE "${lua_dir}")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE LUAI_MAXCCALLS=24 XIAOTAI_LUA_GC_PROFILE)
elseif(CONFIG_STARTER_SCRIPT_APP)
    target_sources(${COMPONENT_LIB} PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/src/starter_script_app.c"
        "${XIAOTAI_REPO_ROOT}/product/src/xiaotai_script_app.c")
endif()

if(CONFIG_STARTER_DUAL_SCRIPT_APP)
    target_sources(${COMPONENT_LIB} PRIVATE
        "${XIAOTAI_REPO_ROOT}/product/src/xiaotai_script_engine.c"
        "${CMAKE_CURRENT_LIST_DIR}/src/starter_script_profile.c")
    set(script_optimized_sources ${xiaotai_lua_core}
        "${XIAOTAI_REPO_ROOT}/product/src/xiaotai_lua_app.c")
    if(CONFIG_STARTER_SCRIPT_MICROPYTHON)
        set(python_dir "${XIAOTAI_REPO_ROOT}/product/third_party/micropython")
        include("${python_dir}/core.cmake")
        set(python_adapter "${XIAOTAI_REPO_ROOT}/product/src/xiaotai_python_app.c")
        target_sources(${COMPONENT_LIB} PRIVATE "${python_adapter}" ${xiaotai_python_core})
        target_include_directories(${COMPONENT_LIB} PRIVATE "${python_dir}" "${python_dir}/port")
        list(APPEND script_optimized_sources "${python_adapter}" ${xiaotai_python_core})
    else()
        target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_SCRIPT_LUA_ONLY)
    endif()
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=vTaskSwitchContext"
                          "-Wl,--wrap=xTaskIncrementTick" "-Wl,--wrap=xTaskIncrementTickOtherCores")
    set(aquarium_source "${XIAOTAI_REPO_ROOT}/product/lua_apps/aquarium.lua")
    # The hash and ROM chunk derive from the same source in this firmware.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${aquarium_source}")
    file(SHA256 "${aquarium_source}" aquarium_source_digest)
    file(SIZE "${aquarium_source}" aquarium_source_size)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE
        XIAOTAI_AQUARIUM_SOURCE_SHA256="${aquarium_source_digest}" XIAOTAI_AQUARIUM_SOURCE_BYTES=${aquarium_source_size})
    set(aquarium_bundle "${CMAKE_CURRENT_BINARY_DIR}/aquarium_default.xsa")
    add_custom_command(OUTPUT "${aquarium_bundle}"
        COMMAND "${PYTHON}" "${XIAOTAI_REPO_ROOT}/tools/script_package.py"
            pack lua aquarm 1 "${aquarium_source}" "${aquarium_bundle}"
            --permission rtc --permission audio --permission ai --permission events --permission keys
        DEPENDS "${aquarium_source}" "${XIAOTAI_REPO_ROOT}/tools/script_package.py"
            "${XIAOTAI_REPO_ROOT}/tools/lua_app.py"
        VERBATIM)
    # Keep BSP/media/SDK flags untouched. These options override IDF's -Og
    # only for interpreter/VM-host source files.
    set_source_files_properties(${script_optimized_sources} PROPERTIES COMPILE_OPTIONS "-O2")
    find_program(script_native_cc NAMES cc clang gcc NO_CMAKE_FIND_ROOT_PATH REQUIRED)
    set(script_luac "${CMAKE_CURRENT_BINARY_DIR}/script_luac_host")
    set(script_luac_src "${XIAOTAI_REPO_ROOT}/tools/firmware/lua_builtin_compiler.c")
    file(GLOB script_lua_headers "${lua_dir}/*.h")
    add_custom_command(OUTPUT "${script_luac}"
        COMMAND "${script_native_cc}" -std=c99 -O2 -DLUAI_MAXCCALLS=24
            "-I${lua_dir}" "${script_luac_src}" ${xiaotai_lua_core} -lm -o "${script_luac}"
        DEPENDS "${script_luac_src}" ${xiaotai_lua_core} ${script_lua_headers}
        VERBATIM)
    set(aquarium_builtin "${CMAKE_CURRENT_BINARY_DIR}/aquarium_builtin.luac")
    add_custom_command(OUTPUT "${aquarium_builtin}"
        COMMAND "${script_luac}" "${aquarium_source}" "${aquarium_builtin}"
        DEPENDS "${script_luac}" "${aquarium_source}" VERBATIM)
    target_add_binary_data(${COMPONENT_LIB} "${aquarium_builtin}" BINARY)
    target_add_binary_data(${COMPONENT_LIB} "${aquarium_bundle}" BINARY)
    if(CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM)
        set(checkpoint_source "${XIAOTAI_REPO_ROOT}/product/lua_apps/aquarium_checkpoint.lua")
        set(checkpoint_pack "${XIAOTAI_REPO_ROOT}/tools/firmware/aquarium_checkpoint_package.py")
        set(checkpoint_bundle "${CMAKE_CURRENT_BINARY_DIR}/aquarium_checkpoint.xsa")
        set(checkpoint_business "${CMAKE_CURRENT_BINARY_DIR}/aquarium_business.lua")
        set(checkpoint_render "${CMAKE_CURRENT_BINARY_DIR}/aquarium_render.lua")
        add_custom_command(OUTPUT "${checkpoint_bundle}" "${checkpoint_business}" "${checkpoint_render}"
            COMMAND "${PYTHON}" "${checkpoint_pack}" "${checkpoint_source}" "${checkpoint_bundle}"
                --business "${checkpoint_business}" --render "${checkpoint_render}"
            DEPENDS "${checkpoint_source}" "${checkpoint_pack}"
                "${XIAOTAI_REPO_ROOT}/tools/script_package.py"
                "${XIAOTAI_REPO_ROOT}/tools/lua_app.py"
            VERBATIM)
        set(checkpoint_roles business)
        if(CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM)
            set(scene_generator "${XIAOTAI_REPO_ROOT}/product/lua_apps/aquarium_scene_spec.py")
            set(scene_source "${CMAKE_CURRENT_BINARY_DIR}/aquarium_scene.lua")
            set(scene_chunk "${CMAKE_CURRENT_BINARY_DIR}/aquarium_scene.luac")
            set(sprite_pack_generator "${XIAOTAI_REPO_ROOT}/product/lua_apps/aquarium_sprite_pack.py")
            set(sprite_pack_bin "${CMAKE_CURRENT_BINARY_DIR}/aquarium_sprites.bin")
            set(scene_core "${XIAOTAI_REPO_ROOT}/product/src/xiaotai_script_scene.c")
            set(scene2d_core "${XIAOTAI_REPO_ROOT}/product/src/xiaotai_scene2d.c")
            add_custom_command(OUTPUT "${scene_chunk}"
                COMMAND "${PYTHON}" "${scene_generator}" "${CMAKE_CURRENT_BINARY_DIR}/scene-data.inc"
                    --lua-asset "${scene_source}"
                COMMAND "${script_luac}" "${scene_source}" "${scene_chunk}"
                DEPENDS "${script_luac}" "${scene_generator}" "${checkpoint_source}"
                VERBATIM)
            add_custom_command(OUTPUT "${sprite_pack_bin}"
                COMMAND "${PYTHON}" "${sprite_pack_generator}" --raw "${sprite_pack_bin}"
                DEPENDS "${sprite_pack_generator}"
                VERBATIM)
            target_add_binary_data(${COMPONENT_LIB} "${scene_chunk}" BINARY)
            target_add_binary_data(${COMPONENT_LIB} "${sprite_pack_bin}" BINARY)
            target_sources(${COMPONENT_LIB} PRIVATE "${scene_core}" "${scene2d_core}")
            target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_STARTER_SCRIPT_HYBRID_AQUARIUM=1)
            set_source_files_properties("${scene_core}" "${scene2d_core}" PROPERTIES COMPILE_OPTIONS "-O2")
        else()
            list(APPEND checkpoint_roles render)
        endif()
        foreach(role IN LISTS checkpoint_roles)
            set(role_source "${checkpoint_${role}}")
            set(role_chunk "${CMAKE_CURRENT_BINARY_DIR}/aquarium_${role}.luac")
            add_custom_command(OUTPUT "${role_chunk}"
                COMMAND "${script_luac}" "${role_source}" "${role_chunk}"
                DEPENDS "${script_luac}" "${role_source}" VERBATIM)
            target_add_binary_data(${COMPONENT_LIB} "${role_chunk}" BINARY)
        endforeach()
        target_add_binary_data(${COMPONENT_LIB} "${checkpoint_bundle}" BINARY)
    endif()
endif()

foreach(asset IN LISTS product_assets)
    get_filename_component(asset_name "${asset}" NAME)
    target_add_binary_data(
        ${COMPONENT_LIB}
        "${XIAOTAI_STARTER_PRODUCT_ASSET_DIR}/${asset}"
        BINARY
        RENAME_TO "${asset_name}"
    )
endforeach()

target_compile_definitions(${COMPONENT_LIB} PRIVATE
    XIAOTAI_PRODUCT_FONT_SIZE=${XIAOTAI_STARTER_PRODUCT_FONT_SIZE})
