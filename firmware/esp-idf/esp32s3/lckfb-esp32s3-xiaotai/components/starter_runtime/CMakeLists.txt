include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/xiaotai_repository.cmake")
xiaotai_find_repository_root(XIAOTAI_REPO_ROOT)
set(XIAOTAI_BOARD_MODEL "lckfb-esp32s3")
set(XIAOTAI_BOARD_MANIFEST "${XIAOTAI_REPO_ROOT}/boards/lckfb/esp32s3/board.json")
include("${XIAOTAI_REPO_ROOT}/platforms/esp-idf/components/starter_runtime/CMakeLists.txt")
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE
        XIAOTAI_BOARD_HAS_RECOGNITION=1
        XIAOTAI_BOARD_VOIP_CAMERA_ROTATION=270
        XIAOTAI_BOARD_VOIP_CONTAIN_ASPECT_RATIO=1.3333333333
    )
endif()
