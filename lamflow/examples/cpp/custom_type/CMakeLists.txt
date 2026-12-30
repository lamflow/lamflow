# examples/cpp/custom_type —— 完整可独立编译的 C++ 工程,演示**自定义类型**在算子间流动。
# 与 hello_world 同姿势:优先消费已装 SDK,仓库内没装 SDK 时回退到从源码构建引擎。
#
#   A) 仓库内直接构建:
#        cmake -S lamflow/examples/cpp/custom_type -B lamflow/examples/cpp/custom_type/build
#        cmake --build lamflow/examples/cpp/custom_type/build
#        ./lamflow/examples/cpp/custom_type/build/custom_type_host       # 输出 out: 0..5
#
#   B) 消费已装 SDK:
#        cmake -S lamflow/examples/cpp/custom_type -B build -Dlamflow_DIR=/opt/lamflow/lib/cmake/lamflow

cmake_minimum_required(VERSION 3.18)
project(lamflow_custom_type LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT TARGET lamflow::lamflow)
  find_package(lamflow QUIET)
  if(NOT lamflow_FOUND)
    message(STATUS "lamflow: 未找到已装 SDK —— 从源码构建引擎(仓库根,驱动 cargo)")
    set(LAMFLOW_BUILD_TESTS OFF)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../../.." "${CMAKE_BINARY_DIR}/lamflow-engine")
  endif()
endif()

add_executable(custom_type_host custom_type_host.cc)
target_link_libraries(custom_type_host PRIVATE lamflow::lamflow)

if(TARGET flow_engine)
  add_dependencies(custom_type_host flow_engine)
endif()
