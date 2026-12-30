// lamflow OpenCL adapter 单元测试 —— 需要 OpenCL 运行时与一个可用设备,并链接引擎库。
//
//   g++ -std=c++17 -Iinclude -Iadapters/opencl/include
//       adapters/opencl/tests/opencl_test.cc core/target/release/liblamflow.a
//       -lOpenCL -lpthread -ldl -lm -o lamflow_opencl_test
//   (以上是一条命令;这里不用反斜杠续行,免得 -Werror=comment 报「多行注释」)
//
// 本测试要证明三件事,它们正是 adapter 的设计依据:
//   1. GPU 负载能作为自定义 payload 类型在图里流动,**core 无需任何改动**;
//   2. 连续的 GPU 段之间**不落主机** —— 中间那一步的包类型是 ocl::Image,不是 LamFlowBuffer;
//   3. 把 GPU 输出接到声明了 LAMFLOW_TYPE_BUFFER 的 CPU 输入,会在**建图期**被拒绝。

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "lamflow/opencl.hpp"

#define CHECK(condition)                                                        \
  do {                                                                          \
    if (!(condition)) {                                                         \
      const char* detail = lamflow_last_error();                                 \
      std::fprintf(stderr, "CHECK failed at %s:%d: %s%s%s\n", __FILE__,         \
                   __LINE__, #condition, (detail && *detail) ? " | " : "",      \
                   (detail && *detail) ? detail : "");                          \
      return EXIT_FAILURE;                                                      \
    }                                                                           \
  } while (false)

namespace {

const char* kScaleSource = R"CLC(
__kernel void scale(__global const float* in, __global float* out, const float factor) {
  const size_t i = get_global_id(0);
  out[i] = in[i] * factor;
}
)CLC";

/// 纯 GPU→GPU 算子:输入输出都是 ocl::Image,中途不碰主机内存。
class ScaleKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSet<lamflow::ocl::Image>(0);
    c.OutputSet<lamflow::ocl::Image>(0);
  }

  lamflow::Status Initialize(lamflow::Context& cc) override {
    factor_ = static_cast<float>(cc.OptionF64("factor", 1.0));
    return lamflow::Status::Ok();
  }

  lamflow::Status Process(lamflow::Context& cc) override {
    lamflow::Packet input = cc.TakeInput(0);
    const lamflow::ocl::Image* image = input.TryGet<lamflow::ocl::Image>();
    if (!image || !image->valid()) return cc.Fail("Scale expects an ocl::Image input");
    const float factor = factor_;
    lamflow::ocl::Image output = lamflow::ocl::EnqueueUnary(
        *image, kScaleSource, "scale",
        [factor](cl_kernel kernel) {
          lamflow::ocl::Check(clSetKernelArg(kernel, 2, sizeof factor, &factor),
                             "clSetKernelArg(2)");
        });
    cc.Emit(0, lamflow::Packet::Make<lamflow::ocl::Image>(std::move(output)));
    return lamflow::Status::Ok();
  }

 private:
  float factor_ = 1.0f;
};

/// 只声明 LAMFLOW_TYPE_BUFFER 输入的 CPU 算子,用于验证建图期类型拒绝。
class CpuOnlyKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSetBuiltin(0, LAMFLOW_TYPE_BUFFER);
    c.OutputSetBuiltin(0, LAMFLOW_TYPE_BUFFER);
  }
  lamflow::Status Process(lamflow::Context& cc) override {
    cc.Emit(0, cc.TakeInput(0));
    return lamflow::Status::Ok();
  }
};

std::string GraphYaml(const char* nodes) {
  return std::string(
             "executors:\n"
             "  - { name: gpu, type: ThreadPoolExecutor, num_threads: 1 }\n"
             "nodes:\n") +
         nodes + "input_ports: [in]\noutput_ports: [out]\n";
}

template <typename F>
bool RejectsInvalidArgument(F fn) {
  try {
    fn();
  } catch (const std::invalid_argument&) {
    return true;
  }
  return false;
}

}  // namespace

// 注册宏会把类型名拼进标识符,故带 `::` 的限定名必须先起别名。
using OclUploadKernel = lamflow::ocl::UploadKernel;
using OclDownloadKernel = lamflow::ocl::DownloadKernel;

LAMFLOW_REGISTER_KERNEL_AS(OclUploadKernel, "OclUpload")
LAMFLOW_REGISTER_KERNEL_AS(OclDownloadKernel, "OclDownload")
LAMFLOW_REGISTER_KERNEL_AS(ScaleKernel, "OclScale")
LAMFLOW_REGISTER_KERNEL_AS(CpuOnlyKernel, "CpuOnly")

int main() {
  // 没有 OpenCL 设备时干净跳过,而不是让 CI 红 —— adapter 是可选件。
  // Allocation must reject both element-count and byte-count overflow before touching OpenCL.
  {
    const int64_t element_overflow_shape[] = {std::numeric_limits<int64_t>::max(), 3};
    bool rejected = false;
    try {
      (void)lamflow::ocl::Image::Allocate(nullptr, LAMFLOW_DTYPE_F32, 2, element_overflow_shape);
    } catch (const std::overflow_error&) {
      rejected = true;
    }
    CHECK(rejected);

    const int64_t byte_overflow_shape[] = {
        static_cast<int64_t>(std::numeric_limits<size_t>::max() / sizeof(double) + 1)};
    rejected = false;
    try {
      (void)lamflow::ocl::Image::Allocate(nullptr, LAMFLOW_DTYPE_F64, 1, byte_overflow_shape);
    } catch (const std::overflow_error&) {
      rejected = true;
    }
    CHECK(rejected);

    const int64_t valid_shape[] = {4};
    rejected = false;
    try {
      (void)lamflow::ocl::Image::Allocate(nullptr, LAMFLOW_DTYPE_F32, 1, valid_shape);
    } catch (const std::invalid_argument& error) {
      rejected = std::string(error.what()).find("context must not be null") != std::string::npos;
    }
    CHECK(rejected);
  }

  try {
    lamflow::ocl::Context::Shared();
  } catch (const std::exception& thrown) {
    std::fprintf(stderr, "skipping: no usable OpenCL device (%s)\n", thrown.what());
    return 77;
  }

  constexpr int64_t kCount = 1024;
  std::vector<float> host(kCount);
  for (int64_t i = 0; i < kCount; ++i) host[i] = static_cast<float>(i);

  // 1) upload -> scale(2) -> scale(3) -> download,连续 GPU 段中间不落主机。
  {
    lamflow::Graph graph = lamflow::Graph::from_yaml(
        GraphYaml("  - { name: up, kernel: OclUpload, executor: gpu, "
                  "input_ports: [in], output_ports: [up] }\n"
                  "  - { name: s1, kernel: OclScale, executor: gpu, "
                  "input_ports: [up], output_ports: [s1], options: { factor: 2.0 } }\n"
                  "  - { name: s2, kernel: OclScale, executor: gpu, "
                  "input_ports: [s1], output_ports: [s2], options: { factor: 3.0 } }\n"
                  "  - { name: down, kernel: OclDownload, executor: gpu, "
                  "input_ports: [s2], output_ports: [out] }\n")
            .c_str());
    CHECK(graph.valid());
    lamflow::Poller poller = graph.add_poller("out");
    lamflow::Input input = graph.input("in");
    CHECK(poller.valid() && input.valid());
    CHECK(graph.start().ok());

    LamFlowBuffer source{};
    source.data = host.data();
    source.ndim = 1;
    source.dtype = LAMFLOW_DTYPE_F32;
    source.shape[0] = kCount;
    source.strides[0] = sizeof(float);
    lamflow::Packet in_packet =
        lamflow::Packet::Adopt(lamflow_packet_from_buffer(&source, /*timestamp=*/0));
    CHECK(!in_packet.IsEmpty());
    CHECK(input.send(std::move(in_packet)).ok());

    std::optional<lamflow::Packet> out = poller.next();
    CHECK(out.has_value());
    LamFlowBuffer result{};
    CHECK(out->AsBuffer(&result));
    CHECK(result.ndim == 1 && result.shape[0] == kCount);
    CHECK(result.dtype == LAMFLOW_DTYPE_F32);
    const float* values = static_cast<const float*>(result.data);
    for (int64_t i = 0; i < kCount; ++i) {
      // 2 * 3 == 6:两级 scale 都生效,说明中间那步确实被消费掉了。
      CHECK(values[i] == static_cast<float>(i) * 6.0f);
    }
    graph.close_all_inputs();
  }

  // 2) 中间边的包类型就是 ocl::Image(不是 LamFlowBuffer)—— 「不落主机」的结构性证据。
  {
    lamflow::Graph graph = lamflow::Graph::from_yaml(
        GraphYaml("  - { name: up, kernel: OclUpload, executor: gpu, "
                  "input_ports: [in], output_ports: [out] }\n")
            .c_str());
    CHECK(graph.valid());
    lamflow::Poller poller = graph.add_poller("out");
    lamflow::Input input = graph.input("in");
    CHECK(graph.start().ok());

    LamFlowBuffer source{};
    source.data = host.data();
    source.ndim = 1;
    source.dtype = LAMFLOW_DTYPE_F32;
    source.shape[0] = kCount;
    source.strides[0] = sizeof(float);
    CHECK(input.send(lamflow::Packet::Adopt(lamflow_packet_from_buffer(&source, /*timestamp=*/0)))
              .ok());

    std::optional<lamflow::Packet> out = poller.next();
    CHECK(out.has_value());
    CHECK(out->Is<lamflow::ocl::Image>());
    const lamflow::ocl::Image* image = out->TryGet<lamflow::ocl::Image>();
    CHECK(image != nullptr && image->valid());
    CHECK(image->element_count() == static_cast<size_t>(kCount));
    LamFlowBuffer not_a_buffer{};
    CHECK(!out->AsBuffer(&not_a_buffer));  // GPU 句柄从不冒充 LamFlowBuffer
    graph.close_all_inputs();
  }

  // 3) 把 GPU 输出接到只收 LAMFLOW_TYPE_BUFFER 的 CPU 输入 —— 必须**建图期**失败。
  //
  // 这是本 adapter 用「自定义类型」而非 LamFlowBuffer.device 字段的全部理由:错误在建图期
  // 就被端口类型校验挡住,而不是留到运行期让 CPU 算子把设备地址当主机地址读。
  {
    bool rejected = false;
    std::string reason;
    try {
      lamflow::Graph graph = lamflow::Graph::from_yaml(
          GraphYaml("  - { name: up, kernel: OclUpload, executor: gpu, "
                    "input_ports: [in], output_ports: [up] }\n"
                    "  - { name: cpu, kernel: CpuOnly, executor: gpu, "
                    "input_ports: [up], output_ports: [out] }\n")
              .c_str());
      rejected = !graph.valid();
    } catch (const std::exception& thrown) {
      rejected = true;
      reason = thrown.what();
    }
    CHECK(rejected);
    // 拒绝理由必须点名两侧的类型,否则说明拦下的是别的问题。
    CHECK(reason.find("lamflow.opencl.Image") != std::string::npos);
    CHECK(reason.find("Buffer") != std::string::npos);
  }

  // 4) 传输边界在触碰 OpenCL 资源之前拒绝空上下文、非 CPU 指针和无效 Image。
  {
    float value = 1.0f;
    LamFlowBuffer buffer{};
    buffer.data = &value;
    buffer.ndim = 1;
    buffer.dtype = LAMFLOW_DTYPE_F32;
    buffer.shape[0] = 1;
    buffer.strides[0] = sizeof(float);
    buffer.device = LAMFLOW_DEVICE_CPU;
    CHECK(RejectsInvalidArgument([&] { (void)lamflow::ocl::Upload(nullptr, buffer); }));

    const std::shared_ptr<lamflow::ocl::Context>& context = lamflow::ocl::Context::Shared();
    buffer.device = 1;
    CHECK(RejectsInvalidArgument([&] { (void)lamflow::ocl::Upload(context, buffer); }));
    buffer.device = LAMFLOW_DEVICE_CPU;
    buffer.data = nullptr;
    CHECK(RejectsInvalidArgument([&] { (void)lamflow::ocl::Upload(context, buffer); }));

    lamflow::ocl::Image invalid;
    CHECK(RejectsInvalidArgument([&] { (void)lamflow::ocl::Download(invalid); }));
    lamflow::ocl::DispatchSpec spec;
    CHECK(RejectsInvalidArgument([&] {
      (void)lamflow::ocl::Enqueue(invalid, spec, kScaleSource, "scale",
                                 [](cl_kernel) {});
    }));
  }

  // 5) kernel 缓存:同源同入口重复取,拿到的是同一个 cl_kernel(图重建才不会重编)。
  {
    const std::shared_ptr<lamflow::ocl::Context>& context = lamflow::ocl::Context::Shared();
    cl_kernel first = context->KernelFor(kScaleSource, "scale");
    cl_kernel again = context->KernelFor(kScaleSource, "scale");
    CHECK(first == again);
  }

  // 6) Clear 必须等待在途 dispatch,再释放 kernel/program;随后同键可重新编译复用。
  {
    const std::shared_ptr<lamflow::ocl::Context>& context = lamflow::ocl::Context::Shared();
    LamFlowBuffer source{};
    source.data = host.data();
    source.ndim = 1;
    source.dtype = LAMFLOW_DTYPE_F32;
    source.shape[0] = kCount;
    source.strides[0] = sizeof(float);
    auto input = lamflow::ocl::Upload(context, source);
    auto scale = [](const lamflow::ocl::Image& image) {
      return lamflow::ocl::EnqueueUnary(
          image, kScaleSource, "scale", [](cl_kernel kernel) {
            const float factor = 2.0f;
            lamflow::ocl::Check(clSetKernelArg(kernel, 2, sizeof factor, &factor),
                               "clSetKernelArg(2)");
          });
    };

    auto output = scale(input);
    const auto cleared = context->ClearKernelCache();
    CHECK(cleared.programs > 0 && cleared.kernels > 0);
    CHECK(context->kernel_cache_stats().programs == 0);
    CHECK(context->kernel_cache_stats().kernels == 0);
    auto packet = lamflow::ocl::Download(output);
    LamFlowBuffer result{};
    CHECK(packet.AsBuffer(&result));
    CHECK(result.ndim == 1 && result.shape[0] == kCount);
    const float* values = static_cast<const float*>(result.data);
    for (int64_t i = 0; i < kCount; ++i) {
      CHECK(values[i] == static_cast<float>(i) * 2.0f);
    }

    auto again = scale(input);
    auto packet_again = lamflow::ocl::Download(again);
    LamFlowBuffer result_again{};
    CHECK(packet_again.AsBuffer(&result_again));
    const float* values_again = static_cast<const float*>(result_again.data);
    for (int64_t i = 0; i < kCount; ++i) {
      CHECK(values_again[i] == static_cast<float>(i) * 2.0f);
    }
    CHECK(context->kernel_cache_stats().programs == 1);
    CHECK(context->kernel_cache_stats().kernels == 1);
  }

  std::fprintf(stderr, "lamflow_opencl_test: all checks passed\n");
  return EXIT_SUCCESS;
}
