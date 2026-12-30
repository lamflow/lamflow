cmake_minimum_required(VERSION 3.22.1)
project(lamflow_android_sdk LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT LAMFLOW_ANDROID_SDK_DIR)
  message(FATAL_ERROR "LAMFLOW_ANDROID_SDK_DIR must point to the installed android-arm64 LamFlow SDK")
endif()

set(LAMFLOW_SDK_INCLUDE "${LAMFLOW_ANDROID_SDK_DIR}/include")
set(LAMFLOW_CORE_ARCHIVE "${LAMFLOW_ANDROID_SDK_DIR}/lib/liblamflow_core.a")
set(LAMFLOW_KERNELS_ARCHIVE "${LAMFLOW_ANDROID_SDK_DIR}/lib/liblamflow_kernels.a")

foreach(_req IN ITEMS "${LAMFLOW_SDK_INCLUDE}/lamflow/flow.h" "${LAMFLOW_CORE_ARCHIVE}" "${LAMFLOW_KERNELS_ARCHIVE}")
  if(NOT EXISTS "${_req}")
    message(FATAL_ERROR "Required LamFlow Android SDK artifact not found: ${_req}")
  endif()
endforeach()

# ---------------------------------------------------------------------------
# 1. liblamflow.so — Prefab-exported shared C ABI engine + bundled C++ kernels.
#    Links both liblamflow_core.a and liblamflow_kernels.a with --whole-archive
#    so every bundled kernel's static constructor runs automatically on load,
#    while --version-script + --exclude-libs,ALL hides libc++_static and Rust
#    internals so downstream apps with ANY ANDROID_STL can link lamflow::lamflow.
# ---------------------------------------------------------------------------
add_library(lamflow SHARED lamflow_link.cc)
target_include_directories(lamflow PUBLIC "${LAMFLOW_SDK_INCLUDE}")
target_link_options(lamflow PRIVATE
  "SHELL:-Wl,--whole-archive ${LAMFLOW_CORE_ARCHIVE} ${LAMFLOW_KERNELS_ARCHIVE} -Wl,--no-whole-archive"
  "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/lamflow_exports.map"
  "-Wl,-z,max-page-size=16384"
  "$<$<NOT:$<CONFIG:Debug>>:-Wl,--strip-debug>"
)
target_link_libraries(lamflow PRIVATE dl m)
set_target_properties(lamflow PROPERTIES
  LINK_DEPENDS "${LAMFLOW_CORE_ARCHIVE};${LAMFLOW_KERNELS_ARCHIVE};${CMAKE_CURRENT_SOURCE_DIR}/lamflow_exports.map"
)

# ---------------------------------------------------------------------------
# 2. liblamflow_jni.so — Thin Kotlin JNI bridge linked dynamically against
#    liblamflow.so so Kotlin dev.lamflow.Graph and any Prefab C++ custom kernels
#    share the exact same process-wide kernel & type registry.
# ---------------------------------------------------------------------------
add_library(lamflow_jni SHARED lamflow_jni.cc)
target_include_directories(lamflow_jni PRIVATE "${LAMFLOW_SDK_INCLUDE}")
target_compile_options(lamflow_jni PRIVATE -Wall -Wextra -Werror)
target_link_options(lamflow_jni PRIVATE
  "-Wl,--exclude-libs,ALL"
  "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/lamflow_jni_exports.map"
  "-Wl,-z,max-page-size=16384"
  "$<$<NOT:$<CONFIG:Debug>>:-Wl,--strip-debug>"
)
target_link_libraries(lamflow_jni PRIVATE lamflow log)
set_target_properties(lamflow_jni PROPERTIES
  LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/lamflow_jni_exports.map"
)
