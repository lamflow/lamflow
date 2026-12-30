cmake_minimum_required(VERSION 3.22.1)
project(lamflow_camerax_vision LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Point LAMFLOW_SDK_DIR to the unpacked lamflow-v0.7.0-android-arm64.tar.gz directory
# (or pass -DCMAKE_PREFIX_PATH=<sdk_dir>). Gradle sets LAMFLOW_SDK_DIR automatically.
set(LAMFLOW_SDK_DIR "" CACHE PATH "Path to unpacked prebuilt LamFlow native SDK")
option(LAMFLOW_BUILD_NATIVE_BENCH "Build standalone native test/benchmark executable" OFF)

if(LAMFLOW_SDK_DIR)
  if(NOT EXISTS "${LAMFLOW_SDK_DIR}/lib/cmake/lamflow/lamflowConfig.cmake")
    message(FATAL_ERROR
      "LAMFLOW_SDK_DIR='${LAMFLOW_SDK_DIR}' does not contain lib/cmake/lamflow/lamflowConfig.cmake. "
      "Download lamflow-v0.7.0-android-arm64.tar.gz or run Gradle :app:downloadLamflowSdk.")
  endif()
  list(PREPEND CMAKE_PREFIX_PATH "${LAMFLOW_SDK_DIR}")
  list(PREPEND CMAKE_FIND_ROOT_PATH "${LAMFLOW_SDK_DIR}")
  find_package(lamflow REQUIRED CONFIG NO_CMAKE_FIND_ROOT_PATH PATHS "${LAMFLOW_SDK_DIR}")
else()
  find_package(lamflow REQUIRED CONFIG NO_CMAKE_FIND_ROOT_PATH)
endif()

add_library(lamflow_camerax_core STATIC
  vision_kernel.cc
  vision_engine.cc
)
target_include_directories(lamflow_camerax_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(lamflow_camerax_core PUBLIC lamflow::kernels)
if(ANDROID)
  target_link_libraries(lamflow_camerax_core PUBLIC log)
endif()

if(ANDROID)
  add_library(lamflow_camerax_jni SHARED
    jni_bridge.cc
  )
  target_link_libraries(lamflow_camerax_jni PRIVATE
    lamflow_camerax_core
    android
    jnigraphics
    log
  )
  target_compile_options(lamflow_camerax_jni PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

if(LAMFLOW_BUILD_NATIVE_BENCH)
  add_executable(lamflow_camerax_bench
    native_bench.cc
  )
  target_link_libraries(lamflow_camerax_bench PRIVATE lamflow_camerax_core)
  target_compile_options(lamflow_camerax_bench PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()
