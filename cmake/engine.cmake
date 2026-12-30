# Cargo builds the pure Rust static core. CMake builds the optional C++ kernels
# and exposes static/shared variants selected by LAMFLOW_BUILD_SHARED_LIBS.

set(_lamflow_optimized "$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>,$<CONFIG:MinSizeRel>>")

set(_lamflow_build_python_ffmpeg_plugins OFF)
set(_lamflow_build_cli_ffmpeg_plugins OFF)

# Python loads the bundled base/image kernels from a plugin too. Plugins resolve
# the host engine at runtime, so the Python extension needs the shared engine.
if(LAMFLOW_BUILD_PYTHON AND NOT LAMFLOW_BUILD_SHARED_LIBS)
  message(FATAL_ERROR "LAMFLOW_BUILD_PYTHON requires LAMFLOW_BUILD_SHARED_LIBS=ON")
endif()

if(LAMFLOW_BUILD_FFMPEG_PLUGINS)
  if(LAMFLOW_BUILD_PYTHON)
    set(_lamflow_build_python_ffmpeg_plugins ON)
  endif()
  if(LAMFLOW_BUILD_CLI)
    set(_lamflow_build_cli_ffmpeg_plugins ON)
  endif()
  if(NOT _lamflow_build_python_ffmpeg_plugins AND
     NOT _lamflow_build_cli_ffmpeg_plugins)
    message(FATAL_ERROR
      "LAMFLOW_BUILD_FFMPEG_PLUGINS requires LAMFLOW_BUILD_PYTHON=ON or LAMFLOW_BUILD_CLI=ON")
  endif()
endif()

if(MSVC)
  set(LAMFLOW_CORE_BUILD_FILENAME "lamflow.lib")
  set(LAMFLOW_CORE_INSTALL_FILENAME "lamflow_core_static.lib")
else()
  set(LAMFLOW_CORE_BUILD_FILENAME "liblamflow.a")
  set(LAMFLOW_CORE_INSTALL_FILENAME "liblamflow_core.a")
endif()

if(LAMFLOW_RUST_TARGET)
  set(_lamflow_rust_target_dir "${LAMFLOW_SRC}/core/target/${LAMFLOW_RUST_TARGET}")
  set(_lamflow_rust_target_args --target "${LAMFLOW_RUST_TARGET}")
else()
  set(_lamflow_rust_target_dir "${LAMFLOW_SRC}/core/target")
  set(_lamflow_rust_target_args)
endif()
set(LAMFLOW_CORE_LIB
    "${_lamflow_rust_target_dir}/$<IF:${_lamflow_optimized},release,debug>/${LAMFLOW_CORE_BUILD_FILENAME}")
set(_lamflow_core_debug "${_lamflow_rust_target_dir}/debug/${LAMFLOW_CORE_BUILD_FILENAME}")
set(_lamflow_core_release "${_lamflow_rust_target_dir}/release/${LAMFLOW_CORE_BUILD_FILENAME}")

find_program(CARGO cargo REQUIRED)
find_package(Threads REQUIRED)

add_custom_target(flow_engine ALL
  BYPRODUCTS "${LAMFLOW_CORE_LIB}"
  COMMAND ${CARGO} build "$<${_lamflow_optimized}:--release>" ${_lamflow_rust_target_args}
  WORKING_DIRECTORY "${LAMFLOW_SRC}/core"
  COMMENT "cargo build ($<IF:${_lamflow_optimized},release,dev> profile) — pure Rust core"
  COMMAND_EXPAND_LISTS VERBATIM USES_TERMINAL)

add_library(lamflow_core_static STATIC IMPORTED GLOBAL)
set_target_properties(lamflow_core_static PROPERTIES
  IMPORTED_CONFIGURATIONS "DEBUG;RELEASE"
  IMPORTED_LOCATION_DEBUG "${_lamflow_core_debug}"
  IMPORTED_LOCATION_RELEASE "${_lamflow_core_release}"
  IMPORTED_LOCATION "${_lamflow_core_debug}"
  MAP_IMPORTED_CONFIG_RELWITHDEBINFO Release
  MAP_IMPORTED_CONFIG_MINSIZEREL Release)
target_include_directories(lamflow_core_static INTERFACE
  "$<BUILD_INTERFACE:${LAMFLOW_SRC}/include>"
  "$<INSTALL_INTERFACE:include>")
target_link_libraries(lamflow_core_static INTERFACE Threads::Threads)
if(WIN32)
  # Rust std uses WaitOnAddress / WakeByAddress* for Windows synchronization.
  target_link_libraries(lamflow_core_static INTERFACE kernel32 ntdll userenv ws2_32 dbghelp synchronization)
else()
  target_link_libraries(lamflow_core_static INTERFACE ${CMAKE_DL_LIBS} m)
endif()
if(MSVC)
  target_compile_options(lamflow_core_static INTERFACE /MD)
endif()
add_library(lamflow::core_static ALIAS lamflow_core_static)

function(_lamflow_whole_archive target)
  set(_libraries ${ARGN})
  if(MSVC)
    target_link_libraries(${target} PRIVATE ${_libraries})
    foreach(_library IN LISTS _libraries)
      target_link_options(${target} PRIVATE "/WHOLEARCHIVE:$<TARGET_FILE:${_library}>")
    endforeach()
  elseif(APPLE)
    target_link_libraries(${target} PRIVATE ${_libraries})
    foreach(_library IN LISTS _libraries)
      target_link_options(${target} PRIVATE
        "SHELL:-Wl,-force_load,$<TARGET_FILE:${_library}>")
    endforeach()
  else()
    target_link_libraries(${target} PRIVATE
      "-Wl,--whole-archive" ${_libraries} "-Wl,--no-whole-archive")
  endif()
endfunction()

function(_lamflow_interface_whole_archive target library)
  if(MSVC)
    target_link_libraries(${target} INTERFACE ${library})
    target_link_options(${target} INTERFACE "/WHOLEARCHIVE:$<TARGET_FILE:${library}>")
  elseif(APPLE)
    target_link_libraries(${target} INTERFACE ${library})
    target_link_options(${target} INTERFACE
      "SHELL:-Wl,-force_load,$<TARGET_FILE:${library}>")
  else()
    # 括号必须是**原子**的:把 --whole-archive / 档案 / --no-whole-archive 作为
    # target_link_libraries 的三个独立条目时,CMake 不保证它们在命令行上相邻,而且会把
    # 重复的裸标志去重。于是**两个**这样的 INTERFACE 目标出现在同一链接闭包里就会塌:
    # 实测 Android 上出现过「档案被提到括号外、括号变空」,静态注册随之静默消失
    # (症状是 `kernel ... not registered`,而 x86 上同一份 CMake 恰好排对、看不出问题)。
    # 用 SHELL: 把三个 token 连同 $<TARGET_FILE:> 放进一条 link option,它们就不可分离,
    # 也不会被跨目标去重 —— 与上面 MSVC / APPLE 两支同一思路。
    target_link_libraries(${target} INTERFACE ${library})
    target_link_options(${target} INTERFACE
      "SHELL:-Wl,--whole-archive $<TARGET_FILE:${library}> -Wl,--no-whole-archive")
  endif()
endfunction()

function(_lamflow_add_windows_exports target)
  if(NOT MSVC)
    return()
  endif()

  file(STRINGS "${LAMFLOW_SRC}/include/lamflow/flow.h" _lamflow_header_lines
       REGEX "^[A-Za-z_][A-Za-z0-9_ *]*lamflow_[a-z_0-9]+\\(")
  set(_lamflow_exports)
  foreach(_line IN LISTS _lamflow_header_lines)
    string(REGEX MATCH "lamflow_[a-z_0-9]+" _symbol "${_line}")
    if(_symbol)
      list(APPEND _lamflow_exports "${_symbol}")
    endif()
  endforeach()
  if(LAMFLOW_BUILD_PYTHON)
    # In-repo Python binding symbols, intentionally absent from public flow.h / C ABI v6.
    list(APPEND _lamflow_exports
      lamflow_internal_graph_close
      lamflow_internal_is_graph_callback)
  endif()
  list(REMOVE_DUPLICATES _lamflow_exports)
  list(SORT _lamflow_exports)

  set(_def "${CMAKE_CURRENT_BINARY_DIR}/${target}.def")
  file(WRITE "${_def}" "EXPORTS\n")
  foreach(_symbol IN LISTS _lamflow_exports)
    file(APPEND "${_def}" "  ${_symbol}\n")
  endforeach()
  target_sources(${target} PRIVATE "${_def}")
endfunction()

file(GLOB _lamflow_base_kernel_sources CONFIGURE_DEPENDS
     "${LAMFLOW_SRC}/cpp/kernels/*.cc"
     "${LAMFLOW_SRC}/cpp/kernels/cv/*.cc")

set(LAMFLOW_FFMPEG_ROOT "" CACHE PATH
  "Optional FFmpeg installation prefix containing include/ and lib/ (used on Windows or when pkg-config is unavailable)")

function(_lamflow_read_ffmpeg_major inc_dir subdir macro out_var)
  set(_major "")
  foreach(_hdr IN ITEMS "version_major.h" "version.h")
    set(_hdr_path "${inc_dir}/${subdir}/${_hdr}")
    if(EXISTS "${_hdr_path}")
      file(STRINGS "${_hdr_path}" _matches
        REGEX "^#[ \t]*define[ \t]+${macro}[ \t]+[0-9]+")
      if(_matches)
        list(GET _matches 0 _line)
        string(REGEX REPLACE
          "^#[ \t]*define[ \t]+${macro}[ \t]+([0-9]+).*$" "\\1"
          _major "${_line}")
        break()
      endif()
    endif()
  endforeach()
  set(${out_var} "${_major}" PARENT_SCOPE)
endfunction()

# Discover FFmpeg headers (and import libraries when need_libs is TRUE) directly
# from LAMFLOW_FFMPEG_ROOT / FFMPEG_ROOT / CMAKE_PREFIX_PATH without pkg-config.
# Used primarily on Windows MSVC where pkg-config is typically absent or emits
# POSIX paths from MSYS2/Strawberry Perl.
function(_lamflow_find_ffmpeg_manual require_v7 need_libs found_var)
  set(${found_var} FALSE PARENT_SCOPE)
  set(_hints)
  foreach(_candidate IN ITEMS
      "${LAMFLOW_FFMPEG_ROOT}" "${FFMPEG_ROOT}"
      "$ENV{LAMFLOW_FFMPEG_ROOT}" "$ENV{FFMPEG_ROOT}")
    if(_candidate)
      list(APPEND _hints "${_candidate}")
    endif()
  endforeach()

  unset(_lamflow_ff_inc CACHE)
  find_path(_lamflow_ff_inc NAMES libavformat/avformat.h
    HINTS ${_hints}
    PATH_SUFFIXES include)
  if(NOT _lamflow_ff_inc)
    return()
  endif()

  _lamflow_read_ffmpeg_major("${_lamflow_ff_inc}" libavformat LIBAVFORMAT_VERSION_MAJOR _v_avformat)
  _lamflow_read_ffmpeg_major("${_lamflow_ff_inc}" libavcodec LIBAVCODEC_VERSION_MAJOR _v_avcodec)
  _lamflow_read_ffmpeg_major("${_lamflow_ff_inc}" libavutil LIBAVUTIL_VERSION_MAJOR _v_avutil)
  _lamflow_read_ffmpeg_major("${_lamflow_ff_inc}" libavdevice LIBAVDEVICE_VERSION_MAJOR _v_avdevice)
  _lamflow_read_ffmpeg_major("${_lamflow_ff_inc}" libswresample LIBSWRESAMPLE_VERSION_MAJOR _v_swresample)
  _lamflow_read_ffmpeg_major("${_lamflow_ff_inc}" libswscale LIBSWSCALE_VERSION_MAJOR _v_swscale)

  foreach(_v IN ITEMS _v_avformat _v_avcodec _v_avutil _v_avdevice _v_swresample _v_swscale)
    if(NOT ${_v})
      return()
    endif()
  endforeach()

  if(require_v7)
    if(NOT (_v_avformat EQUAL 61 AND _v_avcodec EQUAL 61 AND _v_avutil EQUAL 59 AND
            _v_avdevice EQUAL 61 AND _v_swresample EQUAL 5 AND _v_swscale EQUAL 8))
      return()
    endif()
  else()
    if(_v_avformat LESS 59 OR _v_avcodec LESS 59 OR _v_avutil LESS 57 OR
       _v_avdevice LESS 59 OR _v_swresample LESS 4 OR _v_swscale LESS 5)
      return()
    endif()
  endif()

  set(_libs)
  if(need_libs)
    foreach(_comp IN ITEMS avformat avcodec avutil avdevice swresample swscale)
      set(_var "_lamflow_ff_lib_${_comp}")
      unset(${_var} CACHE)
      find_library(${_var} NAMES ${_comp} lib${_comp}
        HINTS ${_hints}
        PATH_SUFFIXES lib lib64)
      if(NOT ${_var})
        return()
      endif()
      list(APPEND _libs "${${_var}}")
    endforeach()
  endif()

  set(_bin_dir "")
  if(WIN32)
    unset(_lamflow_ff_avutil_dll CACHE)
    find_file(_lamflow_ff_avutil_dll NAMES "avutil-${_v_avutil}.dll"
      HINTS ${_hints}
      PATH_SUFFIXES bin)
    if(_lamflow_ff_avutil_dll)
      get_filename_component(_bin_dir "${_lamflow_ff_avutil_dll}" DIRECTORY)
    endif()
  endif()

  set(LAMFLOW_FFMPEG_INCLUDE_DIRS "${_lamflow_ff_inc}" PARENT_SCOPE)
  set(LAMFLOW_FFMPEG_CFLAGS_OTHER "" PARENT_SCOPE)
  set(LAMFLOW_FFMPEG_LIBRARY_DIRS "" PARENT_SCOPE)
  set(LAMFLOW_FFMPEG_LINK_LIBS "${_libs}" PARENT_SCOPE)
  set(LAMFLOW_FFMPEG_BIN_DIR "${_bin_dir}" PARENT_SCOPE)
  set(LAMFLOW_FFMPEG_AVUTIL_MAJOR "${_v_avutil}" PARENT_SCOPE)
  set(${found_var} TRUE PARENT_SCOPE)
endfunction()

function(_lamflow_find_ffmpeg_pkgconfig require_v7 found_var)
  set(${found_var} FALSE PARENT_SCOPE)
  find_package(PkgConfig QUIET)
  if(NOT PKG_CONFIG_FOUND)
    return()
  endif()
  if(require_v7)
    set(_pfx "FFMPEG_V7")
    pkg_check_modules(${_pfx} QUIET IMPORTED_TARGET
      libavformat>=61 libavcodec>=61 libavutil>=59 libavdevice>=61
      libswresample>=5 libswscale>=8)
    if(NOT ${_pfx}_FOUND OR
       ${_pfx}_libavformat_VERSION VERSION_GREATER_EQUAL 62 OR
       ${_pfx}_libavcodec_VERSION VERSION_GREATER_EQUAL 62 OR
       ${_pfx}_libavutil_VERSION VERSION_GREATER_EQUAL 60 OR
       ${_pfx}_libavdevice_VERSION VERSION_GREATER_EQUAL 62 OR
       ${_pfx}_libswresample_VERSION VERSION_GREATER_EQUAL 6 OR
       ${_pfx}_libswscale_VERSION VERSION_GREATER_EQUAL 9)
      return()
    endif()
  else()
    set(_pfx "FFMPEG_CLI")
    pkg_check_modules(${_pfx} QUIET IMPORTED_TARGET
      libavformat>=59 libavcodec>=59 libavutil>=57 libavdevice>=59
      libswresample>=4 libswscale>=5)
    if(NOT ${_pfx}_FOUND)
      return()
    endif()
  endif()

  string(REGEX MATCH "^[0-9]+" _v_avutil "${${_pfx}_libavutil_VERSION}")
  set(LAMFLOW_FFMPEG_INCLUDE_DIRS "${${_pfx}_INCLUDE_DIRS}" PARENT_SCOPE)
  set(LAMFLOW_FFMPEG_CFLAGS_OTHER "${${_pfx}_CFLAGS_OTHER}" PARENT_SCOPE)
  set(LAMFLOW_FFMPEG_LIBRARY_DIRS "${${_pfx}_LIBRARY_DIRS}" PARENT_SCOPE)
  set(LAMFLOW_FFMPEG_LINK_LIBS "PkgConfig::${_pfx}" PARENT_SCOPE)
  set(LAMFLOW_FFMPEG_BIN_DIR "" PARENT_SCOPE)
  set(LAMFLOW_FFMPEG_AVUTIL_MAJOR "${_v_avutil}" PARENT_SCOPE)
  set(${found_var} TRUE PARENT_SCOPE)
endfunction()

macro(_lamflow_find_ffmpeg require_v7 need_libs found_var)
  set(${found_var} FALSE)
  if(WIN32)
    _lamflow_find_ffmpeg_manual(${require_v7} ${need_libs} ${found_var})
    if(NOT ${found_var})
      _lamflow_find_ffmpeg_pkgconfig(${require_v7} ${found_var})
    endif()
  else()
    _lamflow_find_ffmpeg_pkgconfig(${require_v7} ${found_var})
    if(NOT ${found_var})
      _lamflow_find_ffmpeg_manual(${require_v7} ${need_libs} ${found_var})
    endif()
  endif()
endmacro()

set(LAMFLOW_FFMPEG_INCLUDE_DIRS "")
set(LAMFLOW_FFMPEG_CFLAGS_OTHER "")
set(LAMFLOW_FFMPEG_LIBRARY_DIRS "")
set(LAMFLOW_FFMPEG_LINK_LIBS "")
set(LAMFLOW_FFMPEG_BIN_DIR "")
set(LAMFLOW_FFMPEG_AVUTIL_MAJOR "")

if(_lamflow_build_python_ffmpeg_plugins)
  # Python plugins load the user's FFmpeg at runtime. They are compiled against
  # FFmpeg 7.x, but Python-only source builds remain usable when those
  # development files are unavailable (or when only an older ABI is installed).
  # When CLI plugins are also requested, fall back to their FFmpeg 5.1+ minimum
  # and disable only the Python plugins if FFmpeg 7.x is unavailable.
  _lamflow_find_ffmpeg(TRUE "${_lamflow_build_cli_ffmpeg_plugins}" _lamflow_ffmpeg_v7_found)
  if(NOT _lamflow_ffmpeg_v7_found)
    if(_lamflow_build_cli_ffmpeg_plugins)
      _lamflow_find_ffmpeg(FALSE TRUE _lamflow_ffmpeg_cli_found)
      if(NOT _lamflow_ffmpeg_cli_found)
        message(FATAL_ERROR
          "FFmpeg 5.1+ development libraries not found for CLI plugins; install FFmpeg dev libraries or set LAMFLOW_FFMPEG_ROOT")
      endif()
    endif()
    message(WARNING
      "FFmpeg 7.x development libraries not found; Python FFmpeg kernels disabled")
    set(_lamflow_build_python_ffmpeg_plugins OFF)
  endif()
elseif(_lamflow_build_cli_ffmpeg_plugins)
  _lamflow_find_ffmpeg(FALSE TRUE _lamflow_ffmpeg_cli_found)
  if(NOT _lamflow_ffmpeg_cli_found)
    message(FATAL_ERROR
      "FFmpeg 5.1+ development libraries not found for CLI plugins; install FFmpeg dev libraries or set LAMFLOW_FFMPEG_ROOT")
  endif()
endif()

if(_lamflow_build_cli_ffmpeg_plugins)
  add_library(lamflow_ffmpeg_libs INTERFACE)
  if(LAMFLOW_FFMPEG_LINK_LIBS MATCHES "^PkgConfig::")
    target_link_libraries(lamflow_ffmpeg_libs INTERFACE ${LAMFLOW_FFMPEG_LINK_LIBS})
  else()
    target_include_directories(lamflow_ffmpeg_libs INTERFACE ${LAMFLOW_FFMPEG_INCLUDE_DIRS})
    target_compile_options(lamflow_ffmpeg_libs INTERFACE ${LAMFLOW_FFMPEG_CFLAGS_OTHER})
    target_link_libraries(lamflow_ffmpeg_libs INTERFACE ${LAMFLOW_FFMPEG_LINK_LIBS})
  endif()
endif()

# Static SDK consumers may still opt into the bundled kernel archive explicitly;
# CLI and Python hosts always load the same implementations from plugins.
add_library(lamflow_kernels_archive STATIC ${_lamflow_base_kernel_sources})
set_target_properties(lamflow_kernels_archive PROPERTIES
  OUTPUT_NAME lamflow_kernels
  POSITION_INDEPENDENT_CODE ON)
target_include_directories(lamflow_kernels_archive
  PUBLIC
    "$<BUILD_INTERFACE:${LAMFLOW_SRC}/include>"
    "$<INSTALL_INTERFACE:include>"
  PRIVATE
    "${LAMFLOW_ROOT}/third_party/stb"
    "${LAMFLOW_SRC}/cpp/kernels")
target_link_libraries(lamflow_kernels_archive PUBLIC lamflow_core_static)
add_dependencies(lamflow_kernels_archive flow_engine)
if(LAMFLOW_BUILD_PYTHON)
  # Python loads bundled kernels from lamflow_python_cpp_plugin rather than the
  # static SDK archive. Keep the target available if linked explicitly, without
  # compiling it on default wheel builds.
  set_target_properties(lamflow_kernels_archive PROPERTIES EXCLUDE_FROM_ALL TRUE)
endif()

# Keep the ABI/macro assertions under compilation without registering
# AbiProbeKernel in the default runtime registry.
add_library(lamflow_abi_assert OBJECT "${LAMFLOW_SRC}/cpp/abi_assert.cc")
target_include_directories(lamflow_abi_assert PRIVATE "${LAMFLOW_SRC}/include")
add_dependencies(lamflow_abi_assert flow_engine)
add_dependencies(lamflow_kernels_archive lamflow_abi_assert)

add_library(lamflow_kernels INTERFACE)
_lamflow_interface_whole_archive(lamflow_kernels lamflow_kernels_archive)
target_include_directories(lamflow_kernels INTERFACE
  "$<BUILD_INTERFACE:${LAMFLOW_SRC}/include>"
  "$<INSTALL_INTERFACE:include>")
add_library(lamflow::kernels ALIAS lamflow_kernels)

if(LAMFLOW_BUILD_SHARED_LIBS)
  add_library(lamflow_core_shared SHARED "${LAMFLOW_ROOT}/cmake/lamflow_link.cc")
  set_target_properties(lamflow_core_shared PROPERTIES
    OUTPUT_NAME lamflow_core)
  target_include_directories(lamflow_core_shared PUBLIC
    "$<BUILD_INTERFACE:${LAMFLOW_SRC}/include>"
    "$<INSTALL_INTERFACE:include>")
  add_dependencies(lamflow_core_shared flow_engine)
  _lamflow_whole_archive(lamflow_core_shared lamflow_core_static)
  _lamflow_add_windows_exports(lamflow_core_shared)
  add_library(lamflow::core ALIAS lamflow_core_shared)

  if(LAMFLOW_BUILD_PYTHON)
    # The Python extension is only a thin host: bundled base/image kernels are
    # loaded from the same plugin model used by the CLI.
    function(_lamflow_add_python_kernel_plugin target entry)
      add_library(${target} MODULE "${entry}" ${ARGN})
      set_target_properties(${target} PROPERTIES
        PREFIX "lib"
        OUTPUT_NAME "${target}"
        POSITION_INDEPENDENT_CODE ON
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/python"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/python")
      if(WIN32)
        set_property(TARGET ${target} PROPERTY PREFIX "")
      endif()
      target_compile_features(${target} PRIVATE cxx_std_17)
      target_compile_definitions(${target} PRIVATE LAMFLOW_KERNEL_PLUGIN=1)
      target_include_directories(${target} PRIVATE
        "${LAMFLOW_SRC}/include"
        "${LAMFLOW_SRC}/cpp/plugins"
        "${LAMFLOW_SRC}/cpp/kernels"
        "${LAMFLOW_ROOT}/third_party/stb")
      target_link_libraries(${target} PRIVATE lamflow::core ${CMAKE_DL_LIBS})
      if(APPLE)
        set_property(TARGET ${target} PROPERTY SUFFIX ".dylib")
        set_property(TARGET ${target} PROPERTY INSTALL_RPATH "@loader_path")
      elseif(UNIX)
        set_property(TARGET ${target} PROPERTY INSTALL_RPATH "$ORIGIN")
        set_property(TARGET ${target} PROPERTY BUILD_RPATH_USE_ORIGIN TRUE)
      endif()
    endfunction()

    _lamflow_add_python_kernel_plugin(lamflow_python_cpp_plugin
      "${LAMFLOW_SRC}/cpp/plugins/bundled.cc"
      ${_lamflow_base_kernel_sources})
    set_target_properties(lamflow_python_cpp_plugin PROPERTIES
      OUTPUT_NAME "lamflow_cpp_plugin")
  endif()

  if(_lamflow_build_python_ffmpeg_plugins)
    # Python FFmpeg kernels are optional plugins. They use the shared engine and
    # load the user's FFmpeg 7.x libraries at registration time, so neither the
    # extension nor these plugins has a link-time FFmpeg dependency.
    file(GLOB _lamflow_python_audio_plugin_sources CONFIGURE_DEPENDS
         "${LAMFLOW_SRC}/cpp/kernels/audio/*.cc")
    file(GLOB _lamflow_python_video_plugin_sources CONFIGURE_DEPENDS
         "${LAMFLOW_SRC}/cpp/kernels/video/*.cc")

    function(_lamflow_add_python_ffmpeg_plugin target entry)
      add_library(${target} MODULE "${entry}" ${ARGN})
      set_target_properties(${target} PROPERTIES
        PREFIX "lib"
        OUTPUT_NAME "${target}"
        POSITION_INDEPENDENT_CODE ON
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/python/kernels"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/python/kernels")
      if(WIN32)
        set_property(TARGET ${target} PROPERTY PREFIX "")
      endif()
      target_compile_features(${target} PRIVATE cxx_std_17)
      target_compile_definitions(${target} PRIVATE
        LAMFLOW_KERNEL_PLUGIN=1 LAMFLOW_FFMPEG_RUNTIME_LOADER=1)
      target_include_directories(${target} PRIVATE
        "${LAMFLOW_SRC}/include"
        "${LAMFLOW_SRC}/cpp/plugins"
        "${LAMFLOW_SRC}/cpp/kernels"
        "${LAMFLOW_ROOT}/third_party/stb"
        ${LAMFLOW_FFMPEG_INCLUDE_DIRS})
      target_compile_options(${target} PRIVATE ${LAMFLOW_FFMPEG_CFLAGS_OTHER})
      target_link_libraries(${target} PRIVATE lamflow::core ${CMAKE_DL_LIBS})
      if(APPLE)
        set_property(TARGET ${target} PROPERTY SUFFIX ".dylib")
        set_property(TARGET ${target} PROPERTY INSTALL_RPATH "@loader_path/..")
      elseif(UNIX)
        set_property(TARGET ${target} PROPERTY INSTALL_RPATH "$ORIGIN/..")
        set_property(TARGET ${target} PROPERTY BUILD_RPATH_USE_ORIGIN TRUE)
      endif()
    endfunction()

    set(_lamflow_ffmpeg_runtime_sources
      "${LAMFLOW_SRC}/cpp/plugins/ffmpeg_runtime.cc")
    if(NOT WIN32)
      list(APPEND _lamflow_ffmpeg_runtime_sources
        "${LAMFLOW_SRC}/cpp/plugins/ffmpeg_runtime_elf.cc"
        "${LAMFLOW_SRC}/cpp/plugins/ffmpeg_runtime_ld_cache.cc")
    endif()

    _lamflow_add_python_ffmpeg_plugin(lamflow_ffmpeg_audio_plugin
      "${LAMFLOW_SRC}/cpp/plugins/ffmpeg_audio.cc"
      ${_lamflow_ffmpeg_runtime_sources}
      ${_lamflow_python_audio_plugin_sources})
    _lamflow_add_python_ffmpeg_plugin(lamflow_ffmpeg_video_plugin
      "${LAMFLOW_SRC}/cpp/plugins/ffmpeg_video.cc"
      ${_lamflow_ffmpeg_runtime_sources}
      ${_lamflow_python_video_plugin_sources})
  endif()

  add_library(lamflow_complete SHARED "${LAMFLOW_ROOT}/cmake/lamflow_link.cc")
  set_target_properties(lamflow_complete PROPERTIES
    OUTPUT_NAME lamflow)
  target_include_directories(lamflow_complete PUBLIC
    "$<BUILD_INTERFACE:${LAMFLOW_SRC}/include>"
    "$<INSTALL_INTERFACE:include>")
  add_dependencies(lamflow_complete flow_engine)
  _lamflow_whole_archive(lamflow_complete lamflow_core_static)
  _lamflow_add_windows_exports(lamflow_complete)
  if(LAMFLOW_BUILD_PYTHON)
    # Python wheels link and package lamflow_core_shared, not lamflow_complete.
    set_target_properties(lamflow_complete PROPERTIES EXCLUDE_FROM_ALL TRUE)
  endif()
else()
  add_library(lamflow_core INTERFACE)
  target_link_libraries(lamflow_core INTERFACE lamflow_core_static)
  add_library(lamflow::core ALIAS lamflow_core)

  add_library(lamflow_complete INTERFACE)
  target_link_libraries(lamflow_complete INTERFACE lamflow_core_static)
endif()

add_library(lamflow::lamflow ALIAS lamflow_complete)

if(LAMFLOW_BUILD_CLI)
  # The CLI is a separate crate with its own target directory: linking the bundled
  # kernel archive changes its Rust link inputs and must not affect the pure core.
  set(_lamflow_cli_target_dir "${LAMFLOW_SRC}/cli/target")
  if(LAMFLOW_RUST_TARGET)
    set(_lamflow_cli_profile_dir "${_lamflow_cli_target_dir}/${LAMFLOW_RUST_TARGET}")
  else()
    set(_lamflow_cli_profile_dir "${_lamflow_cli_target_dir}")
  endif()
  set(_lamflow_cli_binary
      "${_lamflow_cli_profile_dir}/$<IF:${_lamflow_optimized},release,debug>/lamflow${CMAKE_EXECUTABLE_SUFFIX}")
  set(_lamflow_cli_env "CARGO_TARGET_DIR=${_lamflow_cli_target_dir}")
  set(_lamflow_cli_byproducts "${_lamflow_cli_binary}")
  if(WIN32)
    # Plugins built on Windows import the host C ABI from lamflow.exe.
    set(_lamflow_cli_import_lib
        "${_lamflow_cli_profile_dir}/$<IF:${_lamflow_optimized},release,debug>/lamflow_cli.lib")
    list(APPEND _lamflow_cli_env "LAMFLOW_CLI_IMPORT_LIB=${_lamflow_cli_import_lib}")
    list(APPEND _lamflow_cli_byproducts "${_lamflow_cli_import_lib}")
  endif()
  add_custom_target(lamflow_cli ALL
    BYPRODUCTS ${_lamflow_cli_byproducts}
    COMMAND ${CMAKE_COMMAND} -E env ${_lamflow_cli_env}
            ${CARGO} build "$<${_lamflow_optimized}:--release>"
            ${_lamflow_rust_target_args} --bin lamflow
    WORKING_DIRECTORY "${LAMFLOW_SRC}/cli"
    COMMENT "cargo build ($<IF:${_lamflow_optimized},release,dev> profile) — lamflow CLI"
    COMMAND_EXPAND_LISTS VERBATIM USES_TERMINAL)
endif()
if(LAMFLOW_BUILD_CLI)
  # Compile the existing kernel implementations with deferred registration. The
  # plugin resolves lamflow_* from the host executable instead of linking a second
  # copy of the engine. Build-tree output sits beside the CLI so its default
  # executable-adjacent kernels/ discovery works without environment setup.
  function(_lamflow_add_kernel_plugin target entry use_ffmpeg)
    add_library(${target} MODULE "${entry}" ${ARGN})
    # The output directory is shared with the separately built CLI and may have
    # been removed by a clean or by switching build modes. Recreate it before
    # linking so plugin builds are self-contained.
    add_custom_command(TARGET ${target} PRE_LINK
      COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${target}>"
      VERBATIM)
    set_target_properties(${target} PROPERTIES
      OUTPUT_NAME "${target}"
      PREFIX "lib"
      POSITION_INDEPENDENT_CODE ON
      LIBRARY_OUTPUT_DIRECTORY
        "${_lamflow_cli_profile_dir}/$<IF:${_lamflow_optimized},release,debug>/kernels"
      RUNTIME_OUTPUT_DIRECTORY
        "${_lamflow_cli_profile_dir}/$<IF:${_lamflow_optimized},release,debug>/kernels")
    target_compile_features(${target} PRIVATE cxx_std_17)
    target_compile_definitions(${target} PRIVATE LAMFLOW_KERNEL_PLUGIN=1)
    target_include_directories(${target} PRIVATE
      "${LAMFLOW_SRC}/include" "${LAMFLOW_SRC}/cpp/kernels"
      "${LAMFLOW_ROOT}/third_party/stb")
    if(use_ffmpeg)
      target_link_libraries(${target} PRIVATE lamflow_ffmpeg_libs)
    endif()
    add_dependencies(${target} lamflow_cli)
    if(WIN32)
      target_link_libraries(${target} PRIVATE "${_lamflow_cli_import_lib}")
    elseif(APPLE)
      target_link_options(${target} PRIVATE "-Wl,-undefined,dynamic_lookup")
      set_property(TARGET ${target} APPEND PROPERTY SUFFIX ".dylib")
    elseif(use_ffmpeg AND LAMFLOW_FFMPEG_LIBRARY_DIRS)
      set_target_properties(${target} PROPERTIES
        INSTALL_RPATH "${LAMFLOW_FFMPEG_LIBRARY_DIRS}")
    endif()
  endfunction()

  _lamflow_add_kernel_plugin(lamflow_cpp_plugin
    "${LAMFLOW_SRC}/cpp/plugins/bundled.cc" FALSE
    ${_lamflow_base_kernel_sources})

  if(_lamflow_build_cli_ffmpeg_plugins)
    file(GLOB _lamflow_audio_plugin_sources CONFIGURE_DEPENDS
         "${LAMFLOW_SRC}/cpp/kernels/audio/*.cc")
    file(GLOB _lamflow_video_plugin_sources CONFIGURE_DEPENDS
         "${LAMFLOW_SRC}/cpp/kernels/video/*.cc")
    _lamflow_add_kernel_plugin(lamflow_audio_plugin
      "${LAMFLOW_SRC}/cpp/plugins/ffmpeg_audio.cc" TRUE
      ${_lamflow_audio_plugin_sources})
    _lamflow_add_kernel_plugin(lamflow_video_plugin
      "${LAMFLOW_SRC}/cpp/plugins/ffmpeg_video.cc" TRUE
      ${_lamflow_video_plugin_sources})
  endif()
endif()

# Out-of-tree plugin helper interface: resolves lamflow_* from the host runtime
# instead of linking a second copy of the Rust core.
if(NOT WIN32 OR LAMFLOW_BUILD_CLI OR LAMFLOW_BUILD_SHARED_LIBS)
  add_library(lamflow_plugin INTERFACE)
  target_compile_features(lamflow_plugin INTERFACE cxx_std_17)
  target_compile_definitions(lamflow_plugin INTERFACE LAMFLOW_KERNEL_PLUGIN=1)
  target_include_directories(lamflow_plugin INTERFACE
    "$<BUILD_INTERFACE:${LAMFLOW_SRC}/include>"
    "$<INSTALL_INTERFACE:include>")
  if(APPLE)
    target_link_options(lamflow_plugin INTERFACE "-Wl,-undefined,dynamic_lookup")
  elseif(WIN32)
    if(LAMFLOW_BUILD_CLI)
      target_link_libraries(lamflow_plugin INTERFACE "${_lamflow_cli_import_lib}")
    elseif(LAMFLOW_BUILD_SHARED_LIBS)
      target_link_libraries(lamflow_plugin INTERFACE lamflow_core_shared)
    endif()
  endif()
  if(MSVC)
    target_compile_options(lamflow_plugin INTERFACE /MD)
  endif()
  add_library(lamflow::plugin ALIAS lamflow_plugin)

  function(lamflow_add_plugin target)
    add_library(${target} MODULE ${ARGN})
    set_target_properties(${target} PROPERTIES POSITION_INDEPENDENT_CODE ON)
    if(APPLE)
      set_target_properties(${target} PROPERTIES SUFFIX ".dylib")
    endif()
    target_link_libraries(${target} PRIVATE lamflow::plugin)
    if(WIN32 AND LAMFLOW_BUILD_CLI)
      add_dependencies(${target} lamflow_cli)
    endif()
  endfunction()
endif()
