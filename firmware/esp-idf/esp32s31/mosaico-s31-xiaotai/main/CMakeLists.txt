# The optional TiRTC build (XIAOTAI_TIRTC_DIR, ../CMakeLists.txt) adds the
# backend and its boot probe; the default build has no TiRTC at all.
set(tirtc)
if(XIAOTAI_TIRTC_DIR OR NOT "$ENV{XIAOTAI_TIRTC_DIR}" STREQUAL "")
    set(tirtc xiaotai_rtc_tirtc)
endif()
idf_component_register(SRCS "main.c" "boot_contract.c"
                       PRIV_INCLUDE_DIRS "../generated"
                       PRIV_REQUIRES xiaotai_port xiaotai_framework xiaotai_at xiaotai_hal xiaotai_call xiaotai_ai_chat xiaotai_intercom xiaotai_desk
                                     xiaotai_desk_console xiaotai_bridge xiaotai_contacts esp-mosaico-v3 app_update esp_partition ${tirtc})
if(tirtc)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_S31_TIRTC=1)
endif()
