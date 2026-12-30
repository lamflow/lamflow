cmake_minimum_required(VERSION 3.18)
project(lamflow_opencl_consumer LANGUAGES CXX)

find_package(lamflow REQUIRED COMPONENTS opencl)

add_executable(opencl_sdk_smoke main.cc)
target_link_libraries(opencl_sdk_smoke PRIVATE lamflow::opencl)
