cmake_minimum_required(VERSION 3.18)
project(lamflow_realtime_sinks VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(lamflow CONFIG REQUIRED)
find_package(Threads REQUIRED)

# Locate vendored stb_image_write.h for zero-dependency JPEG encoding in MjpegHttpSink.
set(LAMFLOW_STB_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/stb")
if(NOT EXISTS "${LAMFLOW_STB_DIR}/stb_image_write.h")
  message(FATAL_ERROR "Could not locate third_party/stb/stb_image_write.h at ${LAMFLOW_STB_DIR}")
endif()

function(lamflow_rt_configure tgt)
  target_include_directories(${tgt} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_include_directories(${tgt} SYSTEM PRIVATE "${LAMFLOW_STB_DIR}")
  target_link_libraries(${tgt} PRIVATE Threads::Threads)
  if(UNIX)
    target_link_libraries(${tgt} PRIVATE ${CMAKE_DL_LIBS})
  elseif(WIN32)
    target_link_libraries(${tgt} PRIVATE ws2_32 winmm)
  endif()
  if(MSVC)
    target_compile_options(${tgt} PRIVATE /W4 /WX)
  else()
    target_compile_options(${tgt} PRIVATE -Wall -Wextra -Werror)
  endif()
endfunction()

lamflow_add_plugin(lamflow_realtime_sinks src/plugin.cc)
lamflow_rt_configure(lamflow_realtime_sinks)
set_target_properties(lamflow_realtime_sinks PROPERTIES
  CXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON
)
if(APPLE)
  target_link_options(lamflow_realtime_sinks PRIVATE
    "-Wl,-exported_symbols_list,${CMAKE_CURRENT_SOURCE_DIR}/cmake/exports_macos.txt"
  )
elseif(UNIX)
  target_link_options(lamflow_realtime_sinks PRIVATE
    "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/cmake/exports.map"
  )
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(realtime_sinks_test tests/realtime_sinks_test.cc)
  lamflow_rt_configure(realtime_sinks_test)
  target_link_libraries(realtime_sinks_test PRIVATE lamflow::core_static)
  add_test(NAME realtime_sinks_test COMMAND realtime_sinks_test)

  if(TARGET lamflow::cli)
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_FOUND)
      add_test(
        NAME realtime_sinks_cli_smoke
        COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_smoke.py"
                "$<TARGET_FILE:lamflow::cli>"
                "$<TARGET_FILE_DIR:lamflow_realtime_sinks>"
                "${CMAKE_CURRENT_SOURCE_DIR}/examples/preview_and_audio.yaml"
      )
    endif()
  endif()
endif()
