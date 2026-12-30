cmake_minimum_required(VERSION 3.18)
project(lamflow_opencv_consumer LANGUAGES CXX)

find_package(lamflow REQUIRED COMPONENTS opencv)

add_executable(opencv_sdk_smoke main.cc)
target_link_libraries(opencv_sdk_smoke PRIVATE lamflow::opencv)
