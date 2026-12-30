find_package(OpenCV REQUIRED COMPONENTS core)

add_library(lamflow_opencv_support INTERFACE)
target_include_directories(lamflow_opencv_support INTERFACE
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:include>"
  ${OpenCV_INCLUDE_DIRS})
target_link_libraries(lamflow_opencv_support INTERFACE ${OpenCV_LIBS})

add_library(lamflow_opencv INTERFACE)
add_library(lamflow::opencv ALIAS lamflow_opencv)
set_target_properties(lamflow_opencv PROPERTIES EXPORT_NAME opencv)
target_link_libraries(lamflow_opencv INTERFACE lamflow::lamflow lamflow_opencv_support)

if(LAMFLOW_BUILD_OPENCV_ADAPTER AND LAMFLOW_BUILD_TESTS
   AND NOT LAMFLOW_BUILD_PYTHON
   AND CMAKE_SOURCE_DIR STREQUAL LAMFLOW_ROOT)
  add_executable(lamflow_opencv_test tests/opencv_test.cc)
  target_link_libraries(lamflow_opencv_test PRIVATE lamflow::opencv)
  add_dependencies(lamflow_opencv_test flow_engine)
  add_test(NAME lamflow_opencv_test COMMAND lamflow_opencv_test)
endif()

if(LAMFLOW_BUILD_OPENCV_ADAPTER AND CMAKE_SOURCE_DIR STREQUAL LAMFLOW_ROOT)
  install(FILES include/lamflow/opencv.hpp DESTINATION include/lamflow)
endif()
