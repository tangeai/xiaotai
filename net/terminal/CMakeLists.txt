# SPDX-License-Identifier: MIT
# Publish this module's headers to the host C/C++ contract checks.
xiaotai_host_require(xiaotai_api xiaotai_framework xiaotai_rtc)
add_library(xiaotai_terminal_net_headers INTERFACE)
target_include_directories(xiaotai_terminal_net_headers INTERFACE include)
target_link_libraries(xiaotai_terminal_net_headers INTERFACE xiaotai_api xiaotai_framework xiaotai_rtc)
