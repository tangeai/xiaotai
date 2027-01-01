# SPDX-License-Identifier: MIT
# Included by each platform so the runtime inherits its component's compile flags.
set(xiaotai_live_sources
    live_business.c contact_owner.c view_model.c live_diagnostics.c live_ota.c
    live_session.c live_session_view.c live_session_call.c live_session_busy.c
    call_ring.c call_answer.c call_dial.c call_signal.c
    room_owner.c
    session_worker.c session_drain.c session_lease.c session_system.c
    ai_io_owner.c ai_handoff_owner.c ai_owner.c view_io.c
    live_session_ai.c live_session_pending.c)
set(xiaotai_live_local_sources
    live_session_inputs.c live_session_watch.c live_session_observe.c
    live_session_local.c live_session_sound.c)
if(XT_DEVICE_LISTEN)
    list(APPEND xiaotai_live_sources live_session_watch.c live_session_observe.c live_session_wake.c)
endif()
list(TRANSFORM xiaotai_live_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/src/")
list(APPEND xiaotai_live_sources "${CMAKE_CURRENT_LIST_DIR}/production.c")
# AI sessions share the runtime compile flags. The standalone AI library
# builds only ai_chat.c and remains usable without the live coordinator.
foreach(unit ai_session ai_actions ai_worker ai_handoff)
    list(APPEND xiaotai_live_sources "${CMAKE_CURRENT_LIST_DIR}/../ai_chat/src/${unit}.c")
endforeach()
# Keep the standalone intercom target independent of the live coordinator.
foreach(unit live_session_room room_join room_io)
    list(APPEND xiaotai_live_sources "${CMAKE_CURRENT_LIST_DIR}/../intercom/src/${unit}.c")
endforeach()
list(APPEND xiaotai_live_sources "${CMAKE_CURRENT_LIST_DIR}/../contacts/src/contact_identity.c")
list(TRANSFORM xiaotai_live_local_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/src/")
set(xiaotai_live_ota_transfer "${CMAKE_CURRENT_LIST_DIR}/src/live_ota_transfer.c")

# This list is included before its parent declares the target. Source
# properties keep the switches private even in a monolithic application.
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    include("${CMAKE_CURRENT_LIST_DIR}/features.cmake")
    if(XT_DEVICE_LISTEN)
        set_property(SOURCE ${xiaotai_live_sources} APPEND PROPERTY COMPILE_DEFINITIONS XT_LIVE_WAKE=1)
    endif()
    # Stage the selected data in this build, never search another project's samples.
    set(policy_dir "${XT_GENERATED}")
    if(ESP_PLATFORM)
        idf_build_get_property(policy_project PROJECT_DIR)
        set(policy_dir "${policy_project}/generated")
    endif()
    if(policy_dir AND EXISTS "${policy_dir}/xiaotai_product_policy_gen.h")
        configure_file("${policy_dir}/xiaotai_product_policy_gen.h"
            "${CMAKE_CURRENT_BINARY_DIR}/policy/xiaotai_selected_policy.h" COPYONLY)
        # Monolithic applications also compile the cloud composition here.
        set_property(SOURCE ${xiaotai_live_sources}
            "${CMAKE_CURRENT_LIST_DIR}/../cloud/assembly/live_start.c"
            "${CMAKE_CURRENT_LIST_DIR}/../cloud/assembly/online.c"
            "${CMAKE_CURRENT_LIST_DIR}/../cloud/assembly/binding.c"
            APPEND PROPERTY INCLUDE_DIRECTORIES "${CMAKE_CURRENT_BINARY_DIR}/policy" "${policy_dir}")
    endif()
    set_property(SOURCE ${xiaotai_live_sources} ${xiaotai_live_local_sources}
        # Monolithic applications compile these directly, outside the
        # corresponding component directories.
        "${CMAKE_CURRENT_LIST_DIR}/../call/src/call.c"
        "${CMAKE_CURRENT_LIST_DIR}/../intercom/src/intercom.c"
        "${CMAKE_CURRENT_LIST_DIR}/../ai_chat/src/ai_chat.c"
        "${CMAKE_CURRENT_LIST_DIR}/../cloud/assembly/live_start.c"
        "${CMAKE_CURRENT_LIST_DIR}/../cloud/assembly/live_services.c"
        "${CMAKE_CURRENT_LIST_DIR}/../cloud/assembly/contact_sync.c"
        APPEND PROPERTY COMPILE_DEFINITIONS ${core_feature_definitions})
endif()
