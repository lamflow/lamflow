// gpu_buffer_bridge.cc — OpenCL <-> cross-plugin LamFlowGpuBuffer bridge kernels.
//
// Registers:
// - "OclExportGpuBuffer": lamflow::ocl::Image -> LamFlowGpuBuffer ("lamflow.gpu.Buffer")
// - "OclImportGpuBuffer": LamFlowGpuBuffer ("lamflow.gpu.Buffer") -> lamflow::ocl::Image
#include <string>

#include <lamflow/gpu_buffer.hpp>
#include <lamflow/opencl.hpp>

namespace {

LamFlowGpuLayout ParseLayoutOption(const std::string& s) {
  if (s == "nchw" || s == "NCHW") return LAMFLOW_GPU_LAYOUT_NCHW;
  if (s == "nhwc" || s == "NHWC") return LAMFLOW_GPU_LAYOUT_NHWC;
  if (s == "linear" || s == "LINEAR") return LAMFLOW_GPU_LAYOUT_LINEAR;
  return LAMFLOW_GPU_LAYOUT_UNKNOWN;
}

LamFlowGpuFormat ParseFormatOption(const std::string& s) {
  if (s == "tensor" || s == "TENSOR") return LAMFLOW_GPU_FORMAT_TENSOR;
  if (s == "rgb8" || s == "RGB8") return LAMFLOW_GPU_FORMAT_RGB8;
  if (s == "rgba8" || s == "RGBA8") return LAMFLOW_GPU_FORMAT_RGBA8;
  if (s == "bgr8" || s == "BGR8") return LAMFLOW_GPU_FORMAT_BGR8;
  if (s == "bgra8" || s == "BGRA8") return LAMFLOW_GPU_FORMAT_BGRA8;
  if (s == "r8" || s == "R8") return LAMFLOW_GPU_FORMAT_R8;
  if (s == "rgb_f32" || s == "RGB_F32") return LAMFLOW_GPU_FORMAT_RGB_F32;
  return LAMFLOW_GPU_FORMAT_UNKNOWN;
}

class OclExportGpuBufferKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSet<lamflow::ocl::Image>(0);
    c.OutputSet<LamFlowGpuBuffer>(0);
  }

  lamflow::Status Initialize(lamflow::Context& cc) override {
    layout_ = ParseLayoutOption(cc.OptionStr("layout", ""));
    format_ = ParseFormatOption(cc.OptionStr("format", ""));
    return lamflow::Status::Ok();
  }

  lamflow::Status Process(lamflow::Context& cc) override {
    lamflow::Packet input = cc.TakeInput(0);
    const lamflow::ocl::Image* image = input.TryGet<lamflow::ocl::Image>();
    if (!image || !image->valid()) {
      return cc.Fail("OclExportGpuBuffer expects a valid ocl::Image input");
    }
    cc.Emit(0, lamflow::ocl::ExportGpuBuffer(std::move(input), format_, layout_));
    return lamflow::Status::Ok();
  }

 private:
  LamFlowGpuLayout layout_ = LAMFLOW_GPU_LAYOUT_UNKNOWN;
  LamFlowGpuFormat format_ = LAMFLOW_GPU_FORMAT_UNKNOWN;
};

class OclImportGpuBufferKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSet<LamFlowGpuBuffer>(0);
    c.OutputSet<lamflow::ocl::Image>(0);
  }

  lamflow::Status Process(lamflow::Context& cc) override {
    lamflow::Packet input = cc.TakeInput(0);
    if (!lamflow::gpu::TryGet(input)) {
      return cc.Fail("OclImportGpuBuffer expects a valid LamFlowGpuBuffer input");
    }
    lamflow::ocl::Image img = lamflow::ocl::ImportGpuBuffer(input, lamflow::ocl::Context::Shared());
    cc.Emit(0, lamflow::Packet::Make<lamflow::ocl::Image>(std::move(img)));
    return lamflow::Status::Ok();
  }
};

}  // namespace

LAMFLOW_REGISTER_GPU_BUFFER_TYPE()
LAMFLOW_REGISTER_KERNEL_AS(OclExportGpuBufferKernel, "OclExportGpuBuffer")
LAMFLOW_REGISTER_KERNEL_AS(OclImportGpuBufferKernel, "OclImportGpuBuffer")
