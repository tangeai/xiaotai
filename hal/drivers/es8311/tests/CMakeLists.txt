# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.20)
project(es8311_contract C)
enable_testing()
add_subdirectory(../../../../port port)
add_executable(contract contract.c ../es8311.c)
target_link_libraries(contract PRIVATE xiaotai_port)
target_compile_options(contract PRIVATE -Wall -Wextra -Werror)
add_test(NAME es8311 COMMAND contract)
