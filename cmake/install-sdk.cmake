# Install the native SDK: public headers, pure Rust core, optional kernels, and
# the complete shared library selected by LAMFLOW_BUILD_SHARED_LIBS.

install(FILES
    "${LAMFLOW_SRC}/include/lamflow/flow.h"
    "${LAMFLOW_SRC}/include/lamflow/flow.hpp"
    "${LAMFLOW_SRC}/include/lamflow/flow_platform_log.hpp"
    "${LAMFLOW_SRC}/include/lamflow/gpu_buffer.h"
    "${LAMFLOW_SRC}/include/lamflow/gpu_buffer.hpp"
    "${LAMFLOW_SRC}/include/lamflow/mat.hpp"
    "${LAMFLOW_SRC}/include/lamflow/plugin.h"
    "${LAMFLOW_SRC}/include/lamflow/plugin.hpp"
    DESTINATION include/lamflow)

# Cargo owns the pure Rust archive, so install it as a file rather than a CMake target.
install(FILES "${LAMFLOW_CORE_LIB}"
    DESTINATION lib
    RENAME "${LAMFLOW_CORE_INSTALL_FILENAME}")

install(TARGETS lamflow_kernels_archive
    ARCHIVE DESTINATION lib)

if(LAMFLOW_BUILD_SHARED_LIBS)
  install(TARGETS lamflow_core_shared lamflow_complete
      RUNTIME DESTINATION bin
      LIBRARY DESTINATION lib
      ARCHIVE DESTINATION lib)
endif()

if(LAMFLOW_BUILD_CLI)
  install(PROGRAMS "${_lamflow_cli_binary}"
      DESTINATION bin
      RENAME "lamflow${CMAKE_EXECUTABLE_SUFFIX}")
  if(WIN32)
    install(FILES "${_lamflow_cli_import_lib}"
        DESTINATION lib
        RENAME "lamflow_cli.lib")
  endif()
endif()

if(LAMFLOW_BUILD_CLI)
  install(TARGETS lamflow_cpp_plugin
      RUNTIME DESTINATION bin/kernels
      LIBRARY DESTINATION bin/kernels)
endif()

if(_lamflow_build_cli_ffmpeg_plugins)
  install(TARGETS lamflow_audio_plugin lamflow_video_plugin
      RUNTIME DESTINATION bin/kernels
      LIBRARY DESTINATION bin/kernels)
endif()

include(CMakePackageConfigHelpers)
configure_package_config_file(
    "${LAMFLOW_ROOT}/cmake/lamflowConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/lamflowConfig.cmake"
    INSTALL_DESTINATION lib/cmake/lamflow)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/lamflowConfigVersion.cmake"
    VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/lamflowConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/lamflowConfigVersion.cmake"
    DESTINATION lib/cmake/lamflow)
