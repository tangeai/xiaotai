# SPDX-License-Identifier: MIT
# Included by each platform so the runtime inherits its component's compile flags.
set(xiaotai_live_sources
    live_business.c contact_identity.c view_model.c live_diagnostics.c live_ota.c
    live_session.c live_session_view.c live_session_call.c live_session_busy.c
    call_ring.c call_answer.c call_dial.c call_signal.c
    live_session_room.c room_join.c room_io.c
    session_worker.c session_drain.c session_lease.c session_system.c
    ai_worker.c ai_handoff.c ai_session.c view_io.c
    live_session_ai.c live_session_pending.c)
set(xiaotai_live_local_sources
    live_session_inputs.c live_session_watch.c live_session_observe.c
    live_session_local.c live_session_sound.c)
list(TRANSFORM xiaotai_live_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/src/")
list(APPEND xiaotai_live_sources "${CMAKE_CURRENT_LIST_DIR}/production.c")
list(TRANSFORM xiaotai_live_local_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/src/")
set(xiaotai_live_ota_transfer "${CMAKE_CURRENT_LIST_DIR}/src/live_ota_transfer.c")
