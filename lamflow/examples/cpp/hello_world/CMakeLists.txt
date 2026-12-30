# examples/cpp/hello_world —— 一个**完整、可独立编译**的 C++ 工程,演示如何消费 lamflow 引擎。
# 只依赖 flow.h 这层 C ABI(+ 可选 flow.hpp 糖层),不碰引擎内部。
#
# 两种方式都开箱即用:
#
#   A) 仓库内直接构建(无需先装 SDK)—— 找不到已装的 lamflow 就从源码构建引擎(驱动 cargo):
#        cmake -S lamflow/examples/cpp/hello_world -B lamflow/examples/cpp/hello_world/build
#        cmake --build lamflow/examples/cpp/hello_world/build
#        ./lamflow/examples/cpp/hello_world/build/hello_world_host      # 输出 out: 0..9
#
#   B) 消费已装好的 SDK(外部工程的标准姿势):
#        # 先在仓库根出 SDK:cmake -S . -B build && cmake --build build
#        #                    cmake --install build --prefix /opt/lamflow
#        cmake -S lamflow/examples/cpp/hello_world -B build -Dlamflow_DIR=/opt/lamflow/lib/cmake/lamflow
#        cmake --build build

cmake_minimum_required(VERSION 3.18)
project(lamflow_hello_world LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 已由上层(如某个聚合 CMakeLists)提供 lamflow::kernels 就直接用;否则自己获取:
# 优先已装好的 SDK;仓库内直接构建、没装 SDK 时,回退到从源码构建引擎(仓库根,驱动 cargo)。
# 两种情况最终都拿到 lamflow::kernels(含 core + 静态 bundled kernel 注册)。
if(NOT TARGET lamflow::kernels)
  find_package(lamflow QUIET)
  if(NOT lamflow_FOUND)
    message(STATUS "lamflow: 未找到已装 SDK —— 从源码构建引擎(仓库根,驱动 cargo)")
    set(LAMFLOW_BUILD_TESTS OFF)  # 只要引擎,不建引擎自带的测试
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../../.." "${CMAKE_BINARY_DIR}/lamflow-engine")
  endif()
endif()

add_executable(hello_world_host hello_world_host.cc)
target_link_libraries(hello_world_host PRIVATE lamflow::kernels)

# 源码构建(add_subdirectory)时:确保 cargo 先出库再链接。装了 SDK 时 flow_engine 不存在,跳过。
if(TARGET flow_engine)
  add_dependencies(hello_world_host flow_engine)
endif()
