if(ESP_PLATFORM)
    idf_build_get_property(root PROJECT_DIR)
    idf_component_register(SRCS "${root}/generated/xiaotai_board_gen.c" "board_hooks.c"
                           REQUIRES xiaotai_hal xiaotai_hal_drivers WHOLE_ARCHIVE)
endif()
