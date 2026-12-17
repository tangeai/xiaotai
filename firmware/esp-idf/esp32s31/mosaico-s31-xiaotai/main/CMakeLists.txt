# The optional TiRTC build (XIAOTAI_TIRTC_DIR, ../CMakeLists.txt) adds the
# backend and its boot probe; the default build has no TiRTC at all.
set(tirtc)
if(XIAOTAI_TIRTC_DIR OR NOT "$ENV{XIAOTAI_TIRTC_DIR}" STREQUAL "")
    set(tirtc xiaotai_rtc_tirtc)
endif()
idf_component_register(SRCS "main.c" "boot_contract.c" "status_screen.c" "signaling_check.c" "media_check.c"
                       PRIV_INCLUDE_DIRS "../generated"
                       PRIV_REQUIRES xiaotai_port xiaotai_framework xiaotai_at xiaotai_hal xiaotai_identity xiaotai_discovery xiaotai_desk xiaotai_status_panel
                                     xiaotai_desk_console xiaotai_net xiaotai_signaling xiaotai_rtc xiaotai_media xiaotai_call xiaotai_ai_chat xiaotai_intercom xiaotai_protocol
                                     xiaotai_contacts xiaotai_bridge esp-mosaico-v3 app_update esp_partition ${tirtc})
if(tirtc)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_S31_TIRTC=1)
endif()
