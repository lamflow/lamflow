find_package(OpenCL REQUIRED)
find_package(Threads REQUIRED)

add_library(lamflow_opencl_support INTERFACE)
target_include_directories(lamflow_opencl_support INTERFACE
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:include>")
target_link_libraries(lamflow_opencl_support INTERFACE OpenCL::OpenCL)

add_library(lamflow_opencl INTERFACE)
add_library(lamflow::opencl ALIAS lamflow_opencl)
set_target_properties(lamflow_opencl PROPERTIES EXPORT_NAME opencl)
target_link_libraries(lamflow_opencl INTERFACE lamflow::lamflow lamflow_opencl_support)

# 随 adapter 提供的 GPU 算子。与 cpp/kernels/ 同构:一个算子一个 .cc,`.cc` 里静态自注册,
# 所以图里直接写 `kernel: OclResize` 即可,宿主不必手写注册。
#
# ⚠ whole-archive 是**必需**的,不是优化:静态注册靠全局对象构造,普通静态链接会把
# 「没人引用」的目标文件整个丢掉,注册就静默消失(与 lamflow_kernels 同一处理)。
#
# 与 adapter 头分开成独立 target:头是纯 plumbing(Context/Image/Upload/Download),
# 算子是内容;只想用管道自己写算子的宿主链 lamflow::opencl 就够,不必背上这些算子。
if(LAMFLOW_BUILD_OPENCL_ADAPTER)
  file(GLOB _lamflow_opencl_kernel_sources CONFIGURE_DEPENDS
       "${CMAKE_CURRENT_SOURCE_DIR}/kernels/*.cc")
  add_library(lamflow_opencl_kernels_archive STATIC ${_lamflow_opencl_kernel_sources})
  set_target_properties(lamflow_opencl_kernels_archive PROPERTIES
    OUTPUT_NAME lamflow_opencl_kernels
    POSITION_INDEPENDENT_CODE ON)
  target_link_libraries(lamflow_opencl_kernels_archive PUBLIC lamflow_opencl)
  add_dependencies(lamflow_opencl_kernels_archive flow_engine)

  add_library(lamflow_opencl_kernels INTERFACE)
  _lamflow_interface_whole_archive(lamflow_opencl_kernels lamflow_opencl_kernels_archive)
  target_link_libraries(lamflow_opencl_kernels INTERFACE lamflow_opencl)
  add_library(lamflow::opencl_kernels ALIAS lamflow_opencl_kernels)
  set_target_properties(lamflow_opencl_kernels PROPERTIES EXPORT_NAME opencl_kernels)

  if(COMMAND lamflow_add_plugin AND NOT ANDROID AND NOT IOS AND (NOT WIN32 OR LAMFLOW_BUILD_CLI OR LAMFLOW_BUILD_SHARED_LIBS))
    lamflow_add_plugin(lamflow_opencl_plugin
      "${CMAKE_CURRENT_SOURCE_DIR}/plugin.cc"
      ${_lamflow_opencl_kernel_sources})
    target_link_libraries(lamflow_opencl_plugin PRIVATE lamflow_opencl_support)
  endif()
endif()

if(LAMFLOW_BUILD_OPENCL_ADAPTER AND LAMFLOW_BUILD_TESTS
   AND NOT LAMFLOW_BUILD_PYTHON
   AND CMAKE_SOURCE_DIR STREQUAL LAMFLOW_ROOT)
  add_executable(lamflow_opencl_test tests/opencl_test.cc)
  target_link_libraries(lamflow_opencl_test PRIVATE lamflow::opencl)
  add_dependencies(lamflow_opencl_test flow_engine)
  add_test(NAME lamflow_opencl_test COMMAND lamflow_opencl_test)

  # buffer 池的行为:稳态零新分配(收益指标本身)、池满时的淘汰策略、flags 不同不得互相复用
  # (这条是正确性,不是性能),以及两个上限。与 adapters/vulkan/tests/pool_test.cc 同构。
  add_executable(lamflow_opencl_pool_test tests/pool_test.cc)
  target_link_libraries(lamflow_opencl_pool_test PRIVATE lamflow::opencl)
  add_dependencies(lamflow_opencl_pool_test flow_engine)
  add_test(NAME lamflow_opencl_pool_test COMMAND lamflow_opencl_pool_test)

  # 随 adapter 的算子:链 lamflow::opencl_kernels(OclResize 由该档案静态自注册),
  # 数值逐点对照测试内的 CPU 参考实现。
  add_executable(lamflow_opencl_resize_test tests/resize_test.cc)
  target_link_libraries(lamflow_opencl_resize_test PRIVATE lamflow::opencl_kernels)
  add_dependencies(lamflow_opencl_resize_test flow_engine)
  add_test(NAME lamflow_opencl_resize_test COMMAND lamflow_opencl_resize_test)

  # OclAffine 数值 + 多算子 GPU 驻留链(OclUpload→OclResize→OclAffine→OclDownload,中间不落
  # 主机)。全部算子由 lamflow::opencl_kernels 档案自注册,数值对照测试内的 CPU 参考。
  add_executable(lamflow_opencl_chain_test tests/chain_test.cc)
  target_link_libraries(lamflow_opencl_chain_test PRIVATE lamflow::opencl_kernels)
  add_dependencies(lamflow_opencl_chain_test flow_engine)
  add_test(NAME lamflow_opencl_chain_test COMMAND lamflow_opencl_chain_test)

  # OclColorConvert / OclGaussianBlur / OclToTensor: KernelRunner CPU 参考逐点对照、
  # 契约/参数校验、无设备错误报告以及多算子 GPU 驻留链 + 缓冲池复用测试。
  add_executable(lamflow_opencl_kernels_test tests/kernels_test.cc)
  target_link_libraries(lamflow_opencl_kernels_test PRIVATE lamflow::opencl_kernels)
  add_dependencies(lamflow_opencl_kernels_test flow_engine)
  add_test(NAME lamflow_opencl_kernels_test COMMAND lamflow_opencl_kernels_test)

  add_executable(lamflow_opencl_gpu_buffer_test tests/gpu_buffer_ocl_test.cc)
  target_link_libraries(lamflow_opencl_gpu_buffer_test PRIVATE lamflow::opencl_kernels lamflow::kernels)
  add_dependencies(lamflow_opencl_gpu_buffer_test flow_engine)
  add_test(NAME lamflow_opencl_gpu_buffer_test COMMAND lamflow_opencl_gpu_buffer_test)

  # Deterministic driver/allocation failure injection. This uses a fake OpenCL ABI,
  # so it runs even when no GPU or ICD is installed.
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(lamflow_opencl_failure_test tests/failure_test.cc)
    target_link_libraries(lamflow_opencl_failure_test PRIVATE lamflow::opencl Threads::Threads)
    add_dependencies(lamflow_opencl_failure_test flow_engine)
    target_link_options(
      lamflow_opencl_failure_test PRIVATE
      "LINKER:--wrap=clGetPlatformIDs"
      "LINKER:--wrap=clGetDeviceIDs"
      "LINKER:--wrap=clGetDeviceInfo"
      "LINKER:--wrap=clCreateContext"
      "LINKER:--wrap=clReleaseContext"
      "LINKER:--wrap=clCreateCommandQueue"
      "LINKER:--wrap=clReleaseCommandQueue"
      "LINKER:--wrap=clCreateBuffer"
      "LINKER:--wrap=clReleaseMemObject"
      "LINKER:--wrap=clCreateProgramWithSource"
      "LINKER:--wrap=clBuildProgram"
      "LINKER:--wrap=clGetProgramInfo"
      "LINKER:--wrap=clGetProgramBuildInfo"
      "LINKER:--wrap=clReleaseProgram"
      "LINKER:--wrap=clCreateKernel"
      "LINKER:--wrap=clReleaseKernel"
      "LINKER:--wrap=clSetKernelArg"
      "LINKER:--wrap=clEnqueueNDRangeKernel"
      "LINKER:--wrap=clFinish"
      "LINKER:--wrap=clReleaseEvent"
      "LINKER:--wrap=clEnqueueMapBuffer"
      "LINKER:--wrap=clEnqueueUnmapMemObject"
      "LINKER:--wrap=pthread_mutex_lock")
    add_test(NAME lamflow_opencl_failure_test COMMAND lamflow_opencl_failure_test)
  endif()

  # Optional GPU hardware absence is a real CTest skip, not a passing test.
  set_tests_properties(
    lamflow_opencl_test
    lamflow_opencl_pool_test
    lamflow_opencl_resize_test
    lamflow_opencl_chain_test
    lamflow_opencl_kernels_test
    lamflow_opencl_gpu_buffer_test
    PROPERTIES SKIP_RETURN_CODE 77)
endif()

if(LAMFLOW_BUILD_OPENCL_ADAPTER AND LAMFLOW_BUILD_BENCHMARKS
   AND NOT LAMFLOW_BUILD_PYTHON
   AND CMAKE_SOURCE_DIR STREQUAL LAMFLOW_ROOT)
  # 分阶段基准(upload / dispatch / download / roundtrip)。输出与
  # benchmarks/native_throughput.cc 同一 JSON 形状,可直接喂给 compare_reports.py。
  add_executable(lamflow_opencl_bench benchmarks/opencl_bench.cc)
  target_link_libraries(lamflow_opencl_bench PRIVATE lamflow::opencl)
  # 基准需要 GPU 执行耗时,故为它单独打开 profiling。注意这会让本二进制里
  # dispatch_enqueue 一类的主机侧数字比默认构建偏高约 5µs/次 —— 见 bench 文件头说明。
  target_compile_definitions(lamflow_opencl_bench PRIVATE LAMFLOW_OCL_PROFILING=1)
  add_dependencies(lamflow_opencl_bench flow_engine)
endif()

if(LAMFLOW_BUILD_OPENCL_ADAPTER AND CMAKE_SOURCE_DIR STREQUAL LAMFLOW_ROOT)
  install(FILES include/lamflow/opencl.hpp DESTINATION include/lamflow)
endif()
