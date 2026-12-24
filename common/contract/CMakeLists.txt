# SPDX-License-Identifier: MIT
# Publish this module's headers to the host C/C++ contract checks.
xiaotai_host_require(xiaotai_port)
add_library(xiaotai_views INTERFACE)
target_include_directories(xiaotai_views INTERFACE include)
target_link_libraries(xiaotai_views INTERFACE xiaotai_port)
