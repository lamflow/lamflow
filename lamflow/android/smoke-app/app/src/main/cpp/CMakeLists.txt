cmake_minimum_required(VERSION 3.22.1)
project(lamflow_prefab_smoke LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 1-line Prefab CMake import from io.github.lamflow:lamflow-android
find_package(lamflow-android REQUIRED CONFIG)

add_library(smoke_native SHARED smoke_kernel.cc)
target_link_libraries(smoke_native PRIVATE lamflow-android::lamflow log)
target_link_options(smoke_native PRIVATE "-Wl,-z,max-page-size=16384")

# Out-of-tree Plugin ABI v3 DSO dynamically verified and loaded via LamFlow.verifyPlugin/loadPlugin
add_library(smoke_plugin SHARED smoke_plugin.cc)
target_link_libraries(smoke_plugin PRIVATE lamflow-android::lamflow)
target_link_options(smoke_plugin PRIVATE "-Wl,-z,max-page-size=16384")
