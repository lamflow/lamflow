cmake_minimum_required(VERSION 3.18)
project(lamflow_record_plugin VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(lamflow CONFIG REQUIRED)

lamflow_add_plugin(lamflow_record_plugin src/plugin.cc)
target_include_directories(lamflow_record_plugin PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

add_executable(lamflow-record-diff src/diff_main.cc)
target_include_directories(lamflow-record-diff PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(lamflow-record-diff PRIVATE lamflow::core_static)

include(CTest)
if(BUILD_TESTING)
  add_executable(record_kernel_test tests/record_kernel_test.cc)
  target_include_directories(record_kernel_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(record_kernel_test PRIVATE lamflow::core_static)
  add_test(NAME record_kernel_test COMMAND record_kernel_test)

  if(TARGET lamflow::cli)
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_FOUND)
      add_test(
        NAME record_cli_smoke
        COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_smoke.py"
                "$<TARGET_FILE:lamflow::cli>"
                "$<TARGET_FILE_DIR:lamflow_record_plugin>"
                "$<TARGET_FILE:lamflow-record-diff>"
                "${CMAKE_CURRENT_SOURCE_DIR}/examples/record_pipeline.yaml"
                "${CMAKE_CURRENT_SOURCE_DIR}/examples/replay_pipeline.yaml"
      )
    endif()
  endif()
endif()
