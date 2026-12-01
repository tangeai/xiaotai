include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/xiaotai_repository.cmake")
xiaotai_find_repository_root(XIAOTAI_REPO_ROOT)
include("${XIAOTAI_REPO_ROOT}/platforms/esp-idf/components/starter_runtime/CMakeLists.txt")
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_BOARD_HAS_RECOGNITION=1)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE
        XIAOTAI_BOARD_MODEL="lckfb-esp32s3"
        XIAOTAI_FIRMWARE_FAMILY="xiaotai"
    )
endif()
