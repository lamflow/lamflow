cmake_minimum_required(VERSION 3.18)
project(lamflow_harmonyos_camerax_vision LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Locate the prebuilt static LamFlow SDK (headers + liblamflow_core.a +
# liblamflow_kernels.a + lamflowConfig.cmake).
#
# - On HarmonyOS (OHOS): defaults to entry/libs/lamflow-sdk/<OHOS_ARCH> built by
#   scripts/build_ohos_sdk.sh, or overridden via -DLAMFLOW_OHOS_SDK_DIR=<prefix>.
#   Note: ohos.toolchain.cmake sets CMAKE_FIND_ROOT_PATH_MODE_PACKAGE=ONLY, so
#   we pass NO_CMAKE_FIND_ROOT_PATH when querying the user-supplied SDK prefix.
# - On Linux/macOS/Windows host: pass -DCMAKE_PREFIX_PATH=<host-sdk> or
#   -DLAMFLOW_SDK_DIR=<host-sdk> to build and run lamflow_harmonyos_vision_bench.
if(OHOS)
  set(LAMFLOW_OHOS_SDK_DIR
      "${CMAKE_CURRENT_SOURCE_DIR}/../../../libs/lamflow-sdk/${OHOS_ARCH}"
      CACHE PATH "Path to the HarmonyOS LamFlow static SDK prefix for OHOS_ARCH")
  if(NOT EXISTS "${LAMFLOW_OHOS_SDK_DIR}/lib/cmake/lamflow/lamflowConfig.cmake")
    message(FATAL_ERROR
      "LamFlow HarmonyOS SDK not found at '${LAMFLOW_OHOS_SDK_DIR}'. "
      "Run scripts/build_ohos_sdk.sh --abi ${OHOS_ARCH} first, or pass "
      "-DLAMFLOW_OHOS_SDK_DIR=<sdk-prefix>.")
  endif()
  find_package(lamflow CONFIG REQUIRED
    PATHS "${LAMFLOW_OHOS_SDK_DIR}/lib/cmake/lamflow"
    NO_DEFAULT_PATH
    NO_CMAKE_FIND_ROOT_PATH)
else()
  set(LAMFLOW_SDK_DIR "" CACHE PATH "Optional host LamFlow SDK prefix")
  if(LAMFLOW_SDK_DIR)
    find_package(lamflow CONFIG REQUIRED
      PATHS "${LAMFLOW_SDK_DIR}/lib/cmake/lamflow"
      NO_DEFAULT_PATH)
  else()
    find_package(lamflow CONFIG REQUIRED)
  endif()
endif()

# Portable, OHOS-header-free C++ core (frame adapter + CameraVisionKernel +
# VisionEngine). Built as an OBJECT library so LAMFLOW_REGISTER_KERNEL in
# vision_kernel.cc is always linked into both the NAPI .so and host tests
# without static-archive dead-stripping.
add_library(lamflow_harmonyos_vision_core_obj OBJECT
  frame_adapter.cc
  vision_kernel.cc
  vision_engine.cc
)
set_target_properties(lamflow_harmonyos_vision_core_obj PROPERTIES
  POSITION_INDEPENDENT_CODE ON
)
target_include_directories(lamflow_harmonyos_vision_core_obj PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}"
)
target_link_libraries(lamflow_harmonyos_vision_core_obj PUBLIC
  lamflow::core
  lamflow::kernels
)

if(OHOS)
  add_library(lamflow_camerax_vision SHARED
    $<TARGET_OBJECTS:lamflow_harmonyos_vision_core_obj>
    camera_session.cc
    napi_bridge.cc
  )
  target_include_directories(lamflow_camerax_vision PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
  )
  target_link_libraries(lamflow_camerax_vision PRIVATE
    lamflow::core
    lamflow::kernels
    libace_napi.z.so
    libhilog_ndk.z.so
    libohcamera.so
    libohimage.so
    libimage_receiver.so
    libnative_buffer.so
  )
else()
  option(LAMFLOW_BUILD_NATIVE_BENCH "Build host synthetic test & benchmark executable" ON)
  if(LAMFLOW_BUILD_NATIVE_BENCH)
    add_executable(lamflow_harmonyos_vision_bench
      $<TARGET_OBJECTS:lamflow_harmonyos_vision_core_obj>
      native_bench.cc
    )
    target_include_directories(lamflow_harmonyos_vision_bench PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}"
    )
    target_link_libraries(lamflow_harmonyos_vision_bench PRIVATE
      lamflow::core
      lamflow::kernels
    )
  endif()
endif()
