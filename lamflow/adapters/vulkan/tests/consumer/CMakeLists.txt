cmake_minimum_required(VERSION 3.18)
project(lamflow_vulkan_consumer LANGUAGES CXX)

find_package(lamflow REQUIRED COMPONENTS vulkan)

add_executable(vulkan_sdk_smoke main.cc)
target_link_libraries(vulkan_sdk_smoke PRIVATE lamflow::vulkan)
