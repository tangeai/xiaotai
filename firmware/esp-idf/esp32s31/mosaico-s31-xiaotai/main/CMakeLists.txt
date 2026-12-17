idf_component_register(SRCS "main.c" "boot_contract.c"
                       PRIV_INCLUDE_DIRS "../generated"
                       PRIV_REQUIRES xiaotai_port xiaotai_framework xiaotai_hal xiaotai_call xiaotai_desk
                                     xiaotai_desk_console esp-mosaico-v3 app_update esp_partition)
