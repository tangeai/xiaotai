# SPDX-License-Identifier: MIT
# Publish this module's headers to the host C/C++ contract checks.
xiaotai_host_require(xiaotai_views)
add_library(xiaotai_terminal_view INTERFACE)
target_include_directories(xiaotai_terminal_view INTERFACE include)
target_link_libraries(xiaotai_terminal_view INTERFACE xiaotai_views)
