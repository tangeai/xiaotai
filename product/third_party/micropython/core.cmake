# Generated Embed port. The product supplies GC, lifecycle, and source entry.
file(GLOB xiaotai_python_core CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/py/*.c")
list(APPEND xiaotai_python_core "${CMAKE_CURRENT_LIST_DIR}/port/mphalport.c")
