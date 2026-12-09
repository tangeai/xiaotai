include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/xiaotai_repository.cmake")
xiaotai_find_repository_root(XIAOTAI_REPO_ROOT)
if(XIAOTAI_S3_ACCESSORY_KEY)
    set(XIAOTAI_BOARD_BUTTON_INCLUDE_DIR "${XIAOTAI_REPO_ROOT}/boards/m5stack/cores3-lite")
    set(XIAOTAI_BOARD_BUTTON_SOURCE "${XIAOTAI_BOARD_BUTTON_INCLUDE_DIR}/board_button.c")
    include("${XIAOTAI_REPO_ROOT}/platforms/esp-idf/components/starter_button/CMakeLists.txt")
    if(NOT CMAKE_BUILD_EARLY_EXPANSION)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_S3_ACCESSORY_KEY=1)
    endif()
else()
    idf_component_register(
        SRCS "${XIAOTAI_REPO_ROOT}/boards/m5stack/cores3-lite/board_button.c"
        INCLUDE_DIRS "${XIAOTAI_REPO_ROOT}/platforms/esp-idf/components/starter_button/include")
endif()
