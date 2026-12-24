# SPDX-License-Identifier: MIT
# Publish this module's headers to the host C/C++ contract checks.
xiaotai_host_require(xiaotai_terminal_view)
add_library(xiaotai_terminal_ui_headers INTERFACE)
target_include_directories(xiaotai_terminal_ui_headers INTERFACE include)
target_link_libraries(xiaotai_terminal_ui_headers INTERFACE xiaotai_terminal_view)
