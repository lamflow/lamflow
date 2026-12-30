# python —— pybind11 扩展 _lamflow(由 CMake 编;pybind11 用 third_party 的 git submodule)。
# 只在根 CMakeLists 以 -DLAMFLOW_BUILD_PYTHON=ON 时被 add_subdirectory 进来
# (scikit-build-core 出 wheel 时会开这个开关)。

set(PYBIND11_FINDPYTHON ON)  # 让 pybind11 用现代 FindPython
set(_lamflow_python_components Interpreter Development.Module)
if(LAMFLOW_BUILD_TESTS AND CMAKE_SOURCE_DIR STREQUAL LAMFLOW_ROOT)
  list(APPEND _lamflow_python_components Development)
endif()
find_package(Python REQUIRED COMPONENTS ${_lamflow_python_components})

# pybind11:vendored git submodule(仓库根 third_party/pybind11),不从 pip 抓。
add_subdirectory("${LAMFLOW_ROOT}/third_party/pybind11" pybind11)

# numpy 头:numpy 是运行时依赖(不 vendor),从当前 Python 的 numpy 取 include 路径。
execute_process(
  COMMAND "${Python_EXECUTABLE}" -c "import numpy; print(numpy.get_include())"
  OUTPUT_VARIABLE NUMPY_INCLUDE OUTPUT_STRIP_TRAILING_WHITESPACE
  RESULT_VARIABLE _np_rc)
if(NOT _np_rc EQUAL 0)
  message(FATAL_ERROR "lamflow: 找不到 numpy(编扩展需要 numpy 头)。请 pip install numpy")
endif()

# The extension is a thin host. Base/image kernels live in a plugin, and the
# optional FFmpeg audio/video kernels live in separate plugins.
set(_srcs src/bindings.cc src/dlpack_interop.cc src/kernel_plugin.cc src/python_callback.cc)
if(LAMFLOW_WITH_CV_TEST)
  # 测试专用:把 CV 算子(链 OpenCV)也编进扩展,让 Python 能调用 CvInvertTest。
  list(APPEND _srcs "${LAMFLOW_SRC}/cpp/tests/cv_test_register.cc")
endif()

# 不启用 pybind11 默认附加的 LTO/strip。扩展主体只是薄绑定，Rust 引擎仍按自身
# profile 优化；这里开 GCC full LTO 只会产生串行 LTRANS job 提示并拖慢 wheel 构建。
pybind11_add_module(_lamflow NO_EXTRAS ${_srcs})
target_include_directories(_lamflow PRIVATE "${LAMFLOW_SRC}/include" "${NUMPY_INCLUDE}")
target_link_libraries(_lamflow PRIVATE lamflow::core)
add_dependencies(_lamflow lamflow_python_cpp_plugin)
set_target_properties(_lamflow PROPERTIES INSTALL_RPATH "$ORIGIN")
if(APPLE)
  set_property(TARGET _lamflow PROPERTY INSTALL_RPATH "@loader_path")
endif()
add_dependencies(_lamflow flow_engine)  # cargo 先出库再链

if(LAMFLOW_WITH_CV_TEST)
  target_compile_definitions(_lamflow PRIVATE LAMFLOW_WITH_CV_TEST)
  target_include_directories(_lamflow PRIVATE "${LAMFLOW_SRC}/cpp/tests")
  target_link_libraries(_lamflow PRIVATE lamflow_opencv_support)
endif()

if(LAMFLOW_BUILD_TESTS AND CMAKE_SOURCE_DIR STREQUAL LAMFLOW_ROOT)
  add_executable(python_embedded_reinitialize_test tests/embedded_reinitialize.cc)
  target_link_libraries(python_embedded_reinitialize_test PRIVATE Python::Python)
  add_dependencies(python_embedded_reinitialize_test _lamflow)
  add_test(NAME python_embedded_reinitialize
    COMMAND python_embedded_reinitialize_test)
  set_tests_properties(python_embedded_reinitialize PROPERTIES
    LABELS "python;lifecycle"
    ENVIRONMENT "PYTHONPATH=$<TARGET_FILE_DIR:_lamflow>")

  if(_lamflow_build_python_ffmpeg_plugins AND NOT WIN32)
    # Compile the same native loader used by the extension. This test must not
    # link FFmpeg itself: it preloads a conflicting ABI and verifies the runtime
    # loader neither uses nor publishes those overlapping symbols.
    add_executable(ffmpeg_runtime_isolation_test
      tests/ffmpeg_runtime_isolation_test.cc
      "${LAMFLOW_SRC}/python/src/kernel_plugin.cc")
    target_include_directories(ffmpeg_runtime_isolation_test PRIVATE "${LAMFLOW_SRC}")
    target_link_libraries(ffmpeg_runtime_isolation_test
      PRIVATE lamflow::core ${CMAKE_DL_LIBS})
    add_library(lamflow_ffmpeg_runtime_conflict MODULE
      tests/fixtures/ffmpeg_runtime_conflict.cc)
    add_library(lamflow_ffmpeg_runtime_consumer MODULE
      tests/fixtures/ffmpeg_runtime_consumer.cc)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
      set(_lamflow_avutil_major "${LAMFLOW_FFMPEG_AVUTIL_MAJOR}")
      if(NOT _lamflow_avutil_major)
        message(FATAL_ERROR "LAMFLOW_FFMPEG_AVUTIL_MAJOR is empty; cannot generate libavutil conflict version script")
      endif()
      set(_lamflow_avutil_conflict_map
        "${CMAKE_CURRENT_BINARY_DIR}/ffmpeg_runtime_avutil_conflict.map")
      file(WRITE "${_lamflow_avutil_conflict_map}"
        "LIBAVUTIL_${_lamflow_avutil_major} {\n"
        "  global: av_frame_alloc; av_malloc; lamflow_test_frame_alloc_calls;\n"
        "          lamflow_test_av_malloc_calls;\n"
        "  local: *;\n"
        "};\n")
      target_link_options(lamflow_ffmpeg_runtime_conflict PRIVATE
        "-Wl,--version-script=${_lamflow_avutil_conflict_map}")
    endif()
    add_dependencies(ffmpeg_runtime_isolation_test flow_engine
      lamflow_python_cpp_plugin lamflow_ffmpeg_audio_plugin
      lamflow_ffmpeg_video_plugin lamflow_ffmpeg_runtime_conflict
      lamflow_ffmpeg_runtime_consumer)
    if(APPLE)
      target_link_options(lamflow_ffmpeg_runtime_consumer PRIVATE
        "-Wl,-undefined,dynamic_lookup")
    elseif(UNIX)
      target_link_options(lamflow_ffmpeg_runtime_consumer PRIVATE "-Wl,-z,lazy")
    endif()

    add_test(NAME ffmpeg_runtime_isolation
      COMMAND ffmpeg_runtime_isolation_test
        "$<TARGET_FILE_DIR:lamflow_python_cpp_plugin>"
        "$<TARGET_FILE:lamflow_ffmpeg_runtime_conflict>"
        "$<TARGET_FILE:lamflow_ffmpeg_runtime_consumer>")
    set_tests_properties(ffmpeg_runtime_isolation PROPERTIES
      LABELS "python;ffmpeg;loader")

    # Exercise the allocator/sanitizer contract without linking FFmpeg. Keep
    # the loader itself uninstrumented so the ASan test covers a plugin loaded
    # into an ASan host, not only a loader compiled with ASan.
    add_library(ffmpeg_runtime_loader OBJECT
      "${LAMFLOW_SRC}/cpp/plugins/ffmpeg_runtime.cc"
      "${LAMFLOW_SRC}/cpp/plugins/ffmpeg_runtime_elf.cc"
      "${LAMFLOW_SRC}/cpp/plugins/ffmpeg_runtime_ld_cache.cc")
    target_include_directories(ffmpeg_runtime_loader
      PUBLIC "${LAMFLOW_SRC}" ${LAMFLOW_FFMPEG_INCLUDE_DIRS})
    target_compile_options(ffmpeg_runtime_loader PUBLIC ${LAMFLOW_FFMPEG_CFLAGS_OTHER})
    add_executable(ffmpeg_runtime_allocator_test
      tests/ffmpeg_runtime_allocator_test.cc)
    target_link_libraries(ffmpeg_runtime_allocator_test
      PRIVATE ffmpeg_runtime_loader Threads::Threads ${CMAKE_DL_LIBS})

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
      add_library(lamflow_ffmpeg_runtime_allocator MODULE
        tests/fixtures/ffmpeg_runtime_allocator.cc)
      add_library(lamflow_ffmpeg_runtime_internal_conflict MODULE
        tests/fixtures/ffmpeg_runtime_internal_conflict.cc)
      add_library(lamflow_ffmpeg_runtime_constructor_conflict MODULE
        tests/fixtures/ffmpeg_runtime_constructor_conflict.cc)
      add_library(lamflow_ffmpeg_runtime_constructor_candidate MODULE
        tests/fixtures/ffmpeg_runtime_constructor_candidate.cc)
      target_link_options(lamflow_ffmpeg_runtime_constructor_candidate PRIVATE
        "-Wl,-soname,libavutil.so.${_lamflow_avutil_major}")
      add_executable(ffmpeg_runtime_constructor_test
        tests/ffmpeg_runtime_constructor_test.cc)
      target_link_libraries(ffmpeg_runtime_constructor_test
        PRIVATE ffmpeg_runtime_loader Threads::Threads ${CMAKE_DL_LIBS})
      set(_lamflow_avutil_internal_conflict_map
        "${CMAKE_CURRENT_BINARY_DIR}/ffmpeg_runtime_avutil_internal_conflict.map")
      file(WRITE "${_lamflow_avutil_internal_conflict_map}"
        "LIBAVUTIL_${_lamflow_avutil_major} {\n"
        "  global: av_log; lamflow_test_av_log_calls;\n"
        "  local: *;\n"
        "};\n")
      target_link_options(lamflow_ffmpeg_runtime_internal_conflict PRIVATE
        "-Wl,--version-script=${_lamflow_avutil_internal_conflict_map}")
      add_dependencies(ffmpeg_runtime_isolation_test
        lamflow_ffmpeg_runtime_allocator)
      add_dependencies(ffmpeg_runtime_allocator_test
        lamflow_ffmpeg_runtime_allocator
        lamflow_ffmpeg_runtime_internal_conflict)
      add_dependencies(ffmpeg_runtime_constructor_test
        lamflow_ffmpeg_runtime_constructor_conflict
        lamflow_ffmpeg_runtime_constructor_candidate)

      # Interposition requires RTLD_LOCAL, which is safe only when no host
      # FFmpeg ABI is visible. This case must fail before calling that ABI.
      add_test(NAME ffmpeg_runtime_allocator_host_conflict
        COMMAND ffmpeg_runtime_isolation_test
          "$<TARGET_FILE_DIR:lamflow_python_cpp_plugin>"
          "$<TARGET_FILE:lamflow_ffmpeg_runtime_conflict>"
          "$<TARGET_FILE:lamflow_ffmpeg_runtime_consumer>"
          --expect-load-failure)
      set_tests_properties(ffmpeg_runtime_allocator_host_conflict PROPERTIES
        LABELS "python;ffmpeg;loader;allocator"
        ENVIRONMENT
          "LD_PRELOAD=$<TARGET_FILE:lamflow_ffmpeg_runtime_allocator>")

      add_test(NAME ffmpeg_runtime_allocator_cross_free
        COMMAND ffmpeg_runtime_allocator_test --check-allocator)
      set_tests_properties(ffmpeg_runtime_allocator_cross_free PROPERTIES
        LABELS "python;ffmpeg;loader;allocator"
        ENVIRONMENT
          "LD_PRELOAD=$<TARGET_FILE:lamflow_ffmpeg_runtime_allocator>")

      add_test(NAME ffmpeg_runtime_allocator_internal_conflict
        COMMAND ffmpeg_runtime_allocator_test --expect-internal-conflict
          "$<TARGET_FILE:lamflow_ffmpeg_runtime_internal_conflict>")
      set_tests_properties(ffmpeg_runtime_allocator_internal_conflict PROPERTIES
        LABELS "python;ffmpeg;loader;allocator"
        ENVIRONMENT
          "LD_PRELOAD=$<TARGET_FILE:lamflow_ffmpeg_runtime_allocator>")

      # Constructors run inside dlopen, before any post-load check can reject
      # the object. The preflight validator must catch this conflict first.
      add_test(NAME ffmpeg_runtime_constructor_conflict
        COMMAND ffmpeg_runtime_constructor_test
          "$<TARGET_FILE:lamflow_ffmpeg_runtime_constructor_conflict>"
          "$<TARGET_FILE:lamflow_ffmpeg_runtime_constructor_candidate>")
      set_tests_properties(ffmpeg_runtime_constructor_conflict PROPERTIES
        LABELS "python;ffmpeg;loader;constructor"
        ENVIRONMENT
          "LD_PRELOAD=$<TARGET_FILE:lamflow_ffmpeg_runtime_allocator>")

      # The fallback validator parses ELF metadata before dlopen. Exercise each
      # supported hash layout, malformed table bounds/alignment, exact symbol
      # versions, versioned relocations, and the SHN_ABS policy.
      add_executable(ffmpeg_runtime_elf_test tests/ffmpeg_runtime_elf_test.cc)
      target_include_directories(ffmpeg_runtime_elf_test PRIVATE "${LAMFLOW_ROOT}")
      target_link_libraries(ffmpeg_runtime_elf_test
        PRIVATE ffmpeg_runtime_loader Threads::Threads ${CMAKE_DL_LIBS})
      function(_lamflow_add_ffmpeg_elf_fixture target source)
        add_library(${target} MODULE ${source})
        target_link_options(${target} PRIVATE "-Wl,-soname,lib${target}.so")
      endfunction()
      _lamflow_add_ffmpeg_elf_fixture(lamflow_ffmpeg_runtime_elf_gnu
        tests/fixtures/ffmpeg_runtime_elf_fixture.cc)
      target_compile_definitions(lamflow_ffmpeg_runtime_elf_gnu PRIVATE
        LAMFLOW_ELF_SYMBOL=lamflow_elf_probe_gnu)
      target_link_options(lamflow_ffmpeg_runtime_elf_gnu PRIVATE
        "-Wl,--hash-style=gnu")
      _lamflow_add_ffmpeg_elf_fixture(lamflow_ffmpeg_runtime_elf_sysv
        tests/fixtures/ffmpeg_runtime_elf_fixture.cc)
      target_compile_definitions(lamflow_ffmpeg_runtime_elf_sysv PRIVATE
        LAMFLOW_ELF_SYMBOL=lamflow_elf_probe_sysv)
      target_link_options(lamflow_ffmpeg_runtime_elf_sysv PRIVATE
        "-Wl,--hash-style=sysv")
      _lamflow_add_ffmpeg_elf_fixture(lamflow_ffmpeg_runtime_elf_both
        tests/fixtures/ffmpeg_runtime_elf_fixture.cc)
      target_compile_definitions(lamflow_ffmpeg_runtime_elf_both PRIVATE
        LAMFLOW_ELF_SYMBOL=lamflow_elf_probe_both)
      target_link_options(lamflow_ffmpeg_runtime_elf_both PRIVATE
        "-Wl,--hash-style=both")

      foreach(_version IN ITEMS a b)
        set(_target "lamflow_ffmpeg_runtime_elf_version_${_version}")
        set(_version_name "LAMFLOW_ELF_${_version}")
        string(TOUPPER "${_version_name}" _version_name)
        _lamflow_add_ffmpeg_elf_fixture(${_target}
          tests/fixtures/ffmpeg_runtime_elf_versioned.cc)
        target_compile_definitions(${_target} PRIVATE
          LAMFLOW_ELF_VERSION_NAME=${_version_name})
        set(_map "${CMAKE_CURRENT_BINARY_DIR}/${_target}.map")
        file(WRITE "${_map}"
          "${_version_name} {\n"
          "  global: lamflow_elf_versioned_probe; lamflow_elf_versioned_calls; "
          "lamflow_elf_versioned_reset;\n"
          "};\n")
        target_link_options(${_target} PRIVATE
          "-Wl,--version-script=${_map}" "-Wl,--hash-style=both")
      endforeach()

      # A distinct SONAME with the same symbol version must still conflict.
      _lamflow_add_ffmpeg_elf_fixture(lamflow_ffmpeg_runtime_elf_version_a_copy
        tests/fixtures/ffmpeg_runtime_elf_versioned.cc)
      target_compile_definitions(lamflow_ffmpeg_runtime_elf_version_a_copy PRIVATE
        LAMFLOW_ELF_VERSION_NAME=LAMFLOW_ELF_A)
      target_link_options(lamflow_ffmpeg_runtime_elf_version_a_copy PRIVATE
        "-Wl,--version-script=${CMAKE_CURRENT_BINARY_DIR}/lamflow_ffmpeg_runtime_elf_version_a.map"
        "-Wl,--hash-style=both")

      # Unversioned host definitions can capture versioned relocations, and
      # hidden versioned definitions can capture unversioned relocations.
      _lamflow_add_ffmpeg_elf_fixture(lamflow_ffmpeg_runtime_elf_unversioned
        tests/fixtures/ffmpeg_runtime_elf_unversioned.cc)
      target_link_options(lamflow_ffmpeg_runtime_elf_unversioned PRIVATE
        "-Wl,--hash-style=both")

      _lamflow_add_ffmpeg_elf_fixture(lamflow_ffmpeg_runtime_elf_absolute_same
        tests/fixtures/ffmpeg_runtime_elf_absolute.cc)
      target_compile_definitions(lamflow_ffmpeg_runtime_elf_absolute_same PRIVATE
        LAMFLOW_ELF_ABSOLUTE_VALUE=4660)
      _lamflow_add_ffmpeg_elf_fixture(lamflow_ffmpeg_runtime_elf_absolute_different
        tests/fixtures/ffmpeg_runtime_elf_absolute.cc)
      target_compile_definitions(lamflow_ffmpeg_runtime_elf_absolute_different
        PRIVATE LAMFLOW_ELF_ABSOLUTE_VALUE=22136)

      # Protected definitions bind locally within the defining object, but a
      # dependent DSO can still resolve a same-named global host definition.
      _lamflow_add_ffmpeg_elf_fixture(lamflow_ffmpeg_runtime_elf_protected_host
        tests/fixtures/ffmpeg_runtime_elf_protected_host.cc)
      _lamflow_add_ffmpeg_elf_fixture(lamflow_ffmpeg_runtime_elf_protected_candidate
        tests/fixtures/ffmpeg_runtime_elf_protected_candidate.cc)
      _lamflow_add_ffmpeg_elf_fixture(lamflow_ffmpeg_runtime_elf_protected_consumer
        tests/fixtures/ffmpeg_runtime_elf_protected_consumer.cc)
      target_link_options(lamflow_ffmpeg_runtime_elf_protected_consumer PRIVATE
        "$<TARGET_FILE:lamflow_ffmpeg_runtime_elf_protected_candidate>"
        "-Wl,-rpath,$ORIGIN")
      add_dependencies(lamflow_ffmpeg_runtime_elf_protected_consumer
        lamflow_ffmpeg_runtime_elf_protected_candidate)
      add_dependencies(ffmpeg_runtime_elf_test
        lamflow_ffmpeg_runtime_elf_gnu lamflow_ffmpeg_runtime_elf_sysv
        lamflow_ffmpeg_runtime_elf_both
        lamflow_ffmpeg_runtime_elf_version_a lamflow_ffmpeg_runtime_elf_version_b
        lamflow_ffmpeg_runtime_elf_version_a_copy
        lamflow_ffmpeg_runtime_elf_unversioned
        lamflow_ffmpeg_runtime_elf_absolute_same
        lamflow_ffmpeg_runtime_elf_absolute_different
        lamflow_ffmpeg_runtime_elf_protected_host
        lamflow_ffmpeg_runtime_elf_protected_candidate
        lamflow_ffmpeg_runtime_elf_protected_consumer)
      add_test(NAME ffmpeg_runtime_elf_metadata
        COMMAND "${Python_EXECUTABLE}"
          "${CMAKE_CURRENT_SOURCE_DIR}/tests/ffmpeg_runtime_elf_metadata_test.py"
          "$<TARGET_FILE:ffmpeg_runtime_elf_test>"
          "$<TARGET_FILE:lamflow_ffmpeg_runtime_elf_gnu>"
          "$<TARGET_FILE:lamflow_ffmpeg_runtime_elf_sysv>"
          "$<TARGET_FILE:lamflow_ffmpeg_runtime_elf_both>"
          "$<TARGET_FILE:lamflow_ffmpeg_runtime_elf_version_a>"
          "$<TARGET_FILE:lamflow_ffmpeg_runtime_elf_version_b>"
          "$<TARGET_FILE:lamflow_ffmpeg_runtime_elf_version_a_copy>"
          "$<TARGET_FILE:lamflow_ffmpeg_runtime_elf_unversioned>"
          "$<TARGET_FILE:lamflow_ffmpeg_runtime_elf_absolute_same>"
          "$<TARGET_FILE:lamflow_ffmpeg_runtime_elf_absolute_different>"
          "$<TARGET_FILE:lamflow_ffmpeg_runtime_elf_protected_host>"
          "$<TARGET_FILE:lamflow_ffmpeg_runtime_elf_protected_candidate>"
          "$<TARGET_FILE:lamflow_ffmpeg_runtime_elf_protected_consumer>")
      set_tests_properties(ffmpeg_runtime_elf_metadata PROPERTIES
        LABELS "python;ffmpeg;loader;elf")

      # Resolve unloaded libraries through the same glibc cache consulted by
      # dlopen. Generate real new/old/compat caches with ldconfig, then verify
      # malformed metadata fails closed instead of walking out of bounds.
      add_executable(ffmpeg_runtime_ld_cache_test
        tests/ffmpeg_runtime_ld_cache_test.cc
        "${LAMFLOW_SRC}/cpp/plugins/ffmpeg_runtime_ld_cache.cc")
      target_include_directories(ffmpeg_runtime_ld_cache_test PRIVATE
        "${LAMFLOW_ROOT}")
      add_library(lamflow_ffmpeg_runtime_cache_fixture MODULE
        tests/fixtures/ffmpeg_runtime_cache_fixture.cc)
      target_link_options(lamflow_ffmpeg_runtime_cache_fixture PRIVATE
        "-Wl,-soname,liblamflow_ffmpeg_runtime_cache_fixture.so.1")
      add_dependencies(ffmpeg_runtime_ld_cache_test
        lamflow_ffmpeg_runtime_cache_fixture)
      add_test(NAME ffmpeg_runtime_ld_cache_metadata
        COMMAND "${Python_EXECUTABLE}"
          "${CMAKE_CURRENT_SOURCE_DIR}/tests/ffmpeg_runtime_ld_cache_metadata_test.py"
          "$<TARGET_FILE:ffmpeg_runtime_ld_cache_test>"
          "$<TARGET_FILE:lamflow_ffmpeg_runtime_cache_fixture>")
      set_tests_properties(ffmpeg_runtime_ld_cache_metadata PROPERTIES
        LABELS "python;ffmpeg;loader;ld-cache")
    endif()

    include(CheckCXXSourceCompiles)
    set(CMAKE_REQUIRED_FLAGS "-fsanitize=address")
    set(CMAKE_REQUIRED_LINK_OPTIONS "-fsanitize=address")
    check_cxx_source_compiles("int main() { return 0; }" LAMFLOW_HAVE_ASAN_FLAG)
    unset(CMAKE_REQUIRED_FLAGS)
    unset(CMAKE_REQUIRED_LINK_OPTIONS)
    if(LAMFLOW_HAVE_ASAN_FLAG)
      add_executable(ffmpeg_runtime_asan_test
        tests/ffmpeg_runtime_allocator_test.cc)
      target_compile_options(ffmpeg_runtime_asan_test
        PRIVATE -fsanitize=address -fno-omit-frame-pointer)
      target_link_libraries(ffmpeg_runtime_asan_test
        PRIVATE ffmpeg_runtime_loader Threads::Threads ${CMAKE_DL_LIBS})
      target_link_options(ffmpeg_runtime_asan_test PRIVATE -fsanitize=address)

      add_test(NAME ffmpeg_runtime_asan_cross_free
        COMMAND ffmpeg_runtime_asan_test --asan)
      set_tests_properties(ffmpeg_runtime_asan_cross_free PROPERTIES
        LABELS "python;ffmpeg;loader;asan"
        ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0")
    endif()
  endif()
endif()

# 装进 wheel 的 lamflow 包:scikit-build-core 把 install 产物打进 wheel 的 lamflow/。
install(TARGETS _lamflow lamflow_core_shared lamflow_python_cpp_plugin DESTINATION lamflow)
if(_lamflow_build_python_ffmpeg_plugins)
  install(TARGETS lamflow_ffmpeg_audio_plugin lamflow_ffmpeg_video_plugin
          LIBRARY DESTINATION lamflow/kernels
          RUNTIME DESTINATION lamflow/kernels)
endif()
