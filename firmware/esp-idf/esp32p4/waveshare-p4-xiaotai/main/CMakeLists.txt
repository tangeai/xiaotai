idf_component_register(SRCS "main.c" "status_screen.c" "signaling_check.c"
                       PRIV_INCLUDE_DIRS "../generated"
                       PRIV_REQUIRES xiaotai_port xiaotai_framework xiaotai_hal xiaotai_identity xiaotai_discovery xiaotai_desk xiaotai_status_panel
                                     xiaotai_desk_console xiaotai_net xiaotai_signaling xiaotai_rtc xiaotai_call p4-rev3-v3)
