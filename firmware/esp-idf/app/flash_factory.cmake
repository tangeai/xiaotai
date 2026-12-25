# SPDX-License-Identifier: MIT
# Redirect product flashing from factory (0x10000) to ota_0 (0x200000) so the
# C6 updater partition is preserved, and optionally attach a staged updater.
if(CONFIG_SECURE_FLASH_ENC_ENABLED)
    message(FATAL_ERROR "factory-dual-ota flash redirect does not support CONFIG_SECURE_FLASH_ENC_ENABLED=y.")
endif()
if(NOT CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE)
    message(FATAL_ERROR "factory-dual-ota requires CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y.")
endif()

idf_build_get_property(product_bin PROJECT_BIN)
idf_build_get_property(build_dir BUILD_DIR)
idf_build_get_property(python PYTHON)
partition_table_get_partition_info(product_offset "--partition-name ota_0" "offset")
partition_table_get_partition_info(factory_offset "--partition-name factory" "offset")
partition_table_get_partition_info(factory_size "--partition-name factory" "size")
partition_table_get_partition_info(otadata_offset "--partition-type data --partition-subtype ota" "offset")
partition_table_get_partition_info(otadata_size "--partition-type data --partition-subtype ota" "size")
if(NOT product_offset STREQUAL "0x200000" OR NOT factory_offset STREQUAL "0x10000")
    message(FATAL_ERROR "factory-dual-ota requires factory at 0x10000 and ota_0 at 0x200000 "
                        "(got factory=${factory_offset}, ota_0=${product_offset}).")
endif()
if(NOT otadata_offset OR NOT otadata_size)
    message(FATAL_ERROR "factory-dual-ota requires an otadata partition (data, ota).")
endif()

foreach(target flash app-flash)
    foreach(property FLASH_FILE FLASH_ENTRY IMAGES)
        get_target_property(entries ${target} ${property})
        if(entries)
            list(FILTER entries EXCLUDE REGEX "(^|[^0-9A-Fa-f])${factory_offset}([^0-9A-Fa-f]|$)")
            set_property(TARGET ${target} PROPERTY ${property} "${entries}")
        endif()
    endforeach()
    esptool_py_flash_target_image(${target} app "${product_offset}" "${build_dir}/${product_bin}")
endforeach()

set(_xiaotai_factory_updater "")
if(XIAOTAI_FACTORY_UPDATER_IMG)
    if(NOT EXISTS "${XIAOTAI_FACTORY_UPDATER_IMG}")
        message(FATAL_ERROR "XIAOTAI_FACTORY_UPDATER_IMG does not exist: ${XIAOTAI_FACTORY_UPDATER_IMG}")
    endif()
    set(_xiaotai_factory_updater "${XIAOTAI_FACTORY_UPDATER_IMG}")
elseif(EXISTS "${CMAKE_SOURCE_DIR}/factory/c6-updater.img")
    set(_xiaotai_factory_updater "${CMAKE_SOURCE_DIR}/factory/c6-updater.img")
endif()

if(_xiaotai_factory_updater)
    file(SIZE "${_xiaotai_factory_updater}" _xiaotai_updater_bytes)
    math(EXPR _xiaotai_factory_bytes "${factory_size}")
    if(_xiaotai_updater_bytes GREATER _xiaotai_factory_bytes)
        message(FATAL_ERROR "Factory updater ${_xiaotai_factory_updater} (${_xiaotai_updater_bytes} bytes) "
                            "exceeds factory partition size ${factory_size} (${_xiaotai_factory_bytes} bytes).")
    endif()
    configure_file("${_xiaotai_factory_updater}" "${build_dir}/c6-updater.img" COPYONLY)
    esptool_py_flash_to_partition(flash factory "${build_dir}/c6-updater.img")
else()
    # Without a staged factory updater, point initial otadata directly to ota_0
    # (slot 0) so the bootloader boots the flashed 3.0 app instead of falling
    # back to an unpopulated or stale factory (0x10000) slot.
    set(_xiaotai_otadata_gen "${XIAOTAI_ROOT}/tools/firmware/gen_otadata.py")
    set(_xiaotai_otadata_ota0 "${build_dir}/ota_data_ota0_initial.bin")
    add_custom_command(
        OUTPUT "${_xiaotai_otadata_ota0}"
        COMMAND ${python} "${_xiaotai_otadata_gen}"
                --slot 0
                --size "${otadata_size}"
                --output "${_xiaotai_otadata_ota0}"
        DEPENDS "${_xiaotai_otadata_gen}"
        VERBATIM
        COMMENT "Generating initial otadata image for ota_0 (slot 0)"
    )
    add_custom_target(xiaotai_ota0_otadata ALL DEPENDS "${_xiaotai_otadata_ota0}")
    add_dependencies(flash xiaotai_ota0_otadata)
    if(TARGET otadata-flash)
        add_dependencies(otadata-flash xiaotai_ota0_otadata)
    endif()
    if(TARGET merge-bin)
        add_dependencies(merge-bin xiaotai_ota0_otadata)
    endif()
    set_property(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        APPEND PROPERTY ADDITIONAL_CLEAN_FILES "${_xiaotai_otadata_ota0}")

    set(_xiaotai_otadata_targets flash)
    if(TARGET otadata-flash)
        list(APPEND _xiaotai_otadata_targets otadata-flash)
    endif()
    foreach(target ${_xiaotai_otadata_targets})
        foreach(property FLASH_FILE FLASH_ENTRY IMAGES)
            get_target_property(entries ${target} ${property})
            if(entries)
                list(FILTER entries EXCLUDE REGEX "(^|[^0-9A-Fa-f])${otadata_offset}([^0-9A-Fa-f]|$)")
                set_property(TARGET ${target} PROPERTY ${property} "${entries}")
            endif()
        endforeach()
        esptool_py_flash_target_image(${target} otadata "${otadata_offset}" "${_xiaotai_otadata_ota0}")
    endforeach()
endif()
