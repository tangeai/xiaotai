include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/xiaotai_repository.cmake")
xiaotai_find_repository_root(XIAOTAI_REPO_ROOT)
set(XIAOTAI_BOARD_MODEL "m5stack-esp32s3-cores3-lite")
set(XIAOTAI_BOARD_MANIFEST "${XIAOTAI_REPO_ROOT}/boards/m5stack/cores3-lite/board.json")
include("${XIAOTAI_REPO_ROOT}/platforms/esp-idf/components/starter_runtime/CMakeLists.txt")

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_BOARD_HAS_RECOGNITION=1)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE
        XIAOTAI_BOARD_CAMERA_ROTATION=180
        XIAOTAI_BOARD_VOIP_CAMERA_ROTATION=90
        XIAOTAI_BOARD_VOIP_CONTAIN_ASPECT_RATIO=1.3333333333
    )
endif()
