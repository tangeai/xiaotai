include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/xiaotai_repository.cmake")
xiaotai_find_repository_root(XIAOTAI_REPO_ROOT)
include("${XIAOTAI_REPO_ROOT}/platforms/esp-idf/components/starter_runtime/CMakeLists.txt")

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_BOARD_HAS_RECOGNITION=1)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE
        XIAOTAI_BOARD_MODEL="m5stack-esp32s3-cores3-lite"
        XIAOTAI_FIRMWARE_FAMILY="xiaotai"
        XIAOTAI_BOARD_CAMERA_ROTATION=180
    )
endif()
