include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/xiaotai_repository.cmake")
xiaotai_find_repository_root(XIAOTAI_REPO_ROOT)
set(XIAOTAI_BOARD_BUTTON_INCLUDE_DIR "${XIAOTAI_REPO_ROOT}/boards/m5stack/cores3-lite")
set(XIAOTAI_BOARD_BUTTON_SOURCE "${XIAOTAI_BOARD_BUTTON_INCLUDE_DIR}/board_button.c")
include("${XIAOTAI_REPO_ROOT}/platforms/esp-idf/components/starter_button/CMakeLists.txt")

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE
        XIAOTAI_S3_ACCESSORY_KEY=${XIAOTAI_S3_ACCESSORY_KEY})
endif()
