// gpu_buffer_bridge.cc — Vulkan <-> cross-plugin LamFlowGpuBuffer bridge kernels.
//
// Registers:
// - "VkExportGpuBuffer": lamflow::vk::Image -> LamFlowGpuBuffer ("lamflow.gpu.Buffer")
// - "VkImportGpuBuffer": LamFlowGpuBuffer ("lamflow.gpu.Buffer") -> lamflow::vk::Image
#include <string>

#include <lamflow/gpu_buffer.hpp>
#include <lamflow/vulkan.hpp>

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

class VkExportGpuBufferKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSet<lamflow::vk::Image>(0);
    c.OutputSet<LamFlowGpuBuffer>(0);
  }

  lamflow::Status Initialize(lamflow::Context& cc) override {
    ensure_exportable_fd_ = cc.OptionBool("export_fd", false) ||
                            cc.OptionBool("require_exportable", false);
    layout_ = ParseLayoutOption(cc.OptionStr("layout", ""));
    format_ = ParseFormatOption(cc.OptionStr("format", ""));
    return lamflow::Status::Ok();
  }

  lamflow::Status Process(lamflow::Context& cc) override {
    lamflow::Packet input = cc.TakeInput(0);
    const lamflow::vk::Image* image = input.TryGet<lamflow::vk::Image>();
    if (!image || !image->valid()) {
      return cc.Fail("VkExportGpuBuffer expects a valid vk::Image input");
    }
    lamflow::Packet out = lamflow::vk::ExportGpuBuffer(
        std::move(input), format_, layout_, ensure_exportable_fd_);
    cc.Emit(0, std::move(out));
    return lamflow::Status::Ok();
  }

 private:
  bool ensure_exportable_fd_ = false;
  LamFlowGpuLayout layout_ = LAMFLOW_GPU_LAYOUT_UNKNOWN;
  LamFlowGpuFormat format_ = LAMFLOW_GPU_FORMAT_UNKNOWN;
};

class VkImportGpuBufferKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSet<LamFlowGpuBuffer>(0);
    c.OutputSet<lamflow::vk::Image>(0);
  }

  lamflow::Status Initialize(lamflow::Context& cc) override {
    exportable_ = cc.OptionBool("exportable", false);
    return lamflow::Status::Ok();
  }

  lamflow::Status Process(lamflow::Context& cc) override {
    lamflow::Packet input = cc.TakeInput(0);
    if (!lamflow::gpu::TryGet(input)) {
      return cc.Fail("VkImportGpuBuffer expects a valid LamFlowGpuBuffer input");
    }
    lamflow::vk::Image img = lamflow::vk::ImportGpuBuffer(
        input, lamflow::vk::Context::Shared(), exportable_);
    cc.Emit(0, lamflow::Packet::Make<lamflow::vk::Image>(std::move(img)));
    return lamflow::Status::Ok();
  }

 private:
  bool exportable_ = false;
};

}  // namespace

LAMFLOW_REGISTER_GPU_BUFFER_TYPE()
LAMFLOW_REGISTER_KERNEL_AS(VkExportGpuBufferKernel, "VkExportGpuBuffer")
LAMFLOW_REGISTER_KERNEL_AS(VkImportGpuBufferKernel, "VkImportGpuBuffer")
