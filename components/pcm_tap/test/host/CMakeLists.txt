# SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
# SPDX-License-Identifier: BSL-1.0

cmake_minimum_required(VERSION 3.16)
project(pcm_tap_host_test CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

set(PCM_TAP_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)

add_library(pcm_tap STATIC ${PCM_TAP_ROOT}/pcm_tap.cpp)
target_include_directories(pcm_tap PUBLIC ${PCM_TAP_ROOT}/include)
target_compile_options(pcm_tap PRIVATE -Wall -Wextra -Werror)

enable_testing()

add_executable(pcm_tap_host_test test_pcm_tap.cpp)
target_link_libraries(pcm_tap_host_test PRIVATE pcm_tap Threads::Threads)
target_compile_options(pcm_tap_host_test PRIVATE -Wall -Wextra -Werror -fno-access-control)
add_test(NAME pcm_tap COMMAND pcm_tap_host_test)
