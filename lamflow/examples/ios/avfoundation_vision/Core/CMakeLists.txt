cmake_minimum_required(VERSION 3.18)
project(lamflow_ios_vision_core LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(LAMFLOW_BUILD_NATIVE_BENCH "Build the host synthetic test and benchmark runner" ON)
set(LAMFLOW_SDK_DIR "" CACHE PATH "Optional LamFlow installed SDK prefix")

if(LAMFLOW_SDK_DIR)
  find_package(lamflow CONFIG REQUIRED
    PATHS "${LAMFLOW_SDK_DIR}/lib/cmake/lamflow"
    NO_DEFAULT_PATH
    NO_CMAKE_FIND_ROOT_PATH
  )
else()
  find_package(lamflow CONFIG REQUIRED)
endif()

add_library(lamflow_ios_vision_core_obj OBJECT
  frame_adapter.cc
  vision_kernel.cc
  vision_engine.cc
  vision_bridge.cc
)
set_target_properties(lamflow_ios_vision_core_obj PROPERTIES
  POSITION_INDEPENDENT_CODE ON
)
target_include_directories(lamflow_ios_vision_core_obj PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}"
)
target_link_libraries(lamflow_ios_vision_core_obj PUBLIC
  lamflow::core
  lamflow::kernels
)

if(NOT MSVC)
  target_compile_options(lamflow_ios_vision_core_obj PRIVATE -Wall -Wextra)
endif()

if(LAMFLOW_BUILD_NATIVE_BENCH AND NOT IOS)
  add_executable(lamflow_ios_vision_bench
    $<TARGET_OBJECTS:lamflow_ios_vision_core_obj>
    native_bench.cc
  )
  target_include_directories(lamflow_ios_vision_bench PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
  )
  target_link_libraries(lamflow_ios_vision_bench PRIVATE
    lamflow::core
    lamflow::kernels
  )
endif()
