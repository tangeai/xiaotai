# SPDX-License-Identifier: MIT
# Hosted force-includes its master config. Keep those usage requirements
# private to the one consumer so mqtt.c retains its audited compile flags.
function(xiaotai_attach_coprocessor port source hosted)
    add_library(xiaotai_hosted_backend STATIC "${source}")
    target_include_directories(xiaotai_hosted_backend PRIVATE
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../include"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../common")
    target_link_libraries(xiaotai_hosted_backend PRIVATE ${hosted})
    target_link_libraries(${port} PRIVATE xiaotai_hosted_backend)
endfunction()
