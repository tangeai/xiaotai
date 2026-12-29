# SPDX-License-Identifier: MIT
# Local to the consuming directory. Do not export product flags to dependencies.
set(core_feature_definitions "")
foreach(feature CALL WECHAT AI_TALK ROOM LIVE_VIEW VIDEO_CALL)
    if(NOT DEFINED XIAOTAI_FEATURE_${feature})
        list(APPEND core_feature_definitions "XIAOTAI_FEATURE_${feature}=1")
    else()
        list(APPEND core_feature_definitions "XIAOTAI_FEATURE_${feature}=$<BOOL:${XIAOTAI_FEATURE_${feature}}>")
    endif()
endforeach()
if(DEFINED XIAOTAI_FEATURE_REMOTE_CONTROL)
    list(APPEND core_feature_definitions "XIAOTAI_FEATURE_REMOTE_CONTROL=$<BOOL:${XIAOTAI_FEATURE_REMOTE_CONTROL}>")
endif()
