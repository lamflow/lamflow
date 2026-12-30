// gpu_buffer_host.cc — Zero-copy host LamFlowBuffer <-> cross-plugin LamFlowGpuBuffer bridge kernels.
//
// Registers:
// - "GpuBufferFromHost": LAMFLOW_TYPE_BUFFER (CPU) -> LamFlowGpuBuffer (zero-copy borrow)
// - "GpuBufferToHost":   LamFlowGpuBuffer -> LAMFLOW_TYPE_BUFFER (sync wait + host map/download)
#include <cstdint>
#include <string>

#include <lamflow/gpu_buffer.hpp>

namespace {

struct BorrowedHostOwner {
  lamflow::Packet packet;
  const void* data = nullptr;
  size_t byte_size = 0;
};

int BorrowedHostMap(void* owner_ctx, void** out_ptr, size_t* out_bytes) {
  auto* owner = static_cast<BorrowedHostOwner*>(owner_ctx);
  if (!owner || !owner->data || !out_ptr || !out_bytes) return LAMFLOW_ERR_INVALID_ARG;
  *out_ptr = const_cast<void*>(owner->data);
  *out_bytes = owner->byte_size;
  return LAMFLOW_OK;
}

void BorrowedHostUnmap(void* /*owner_ctx*/, void* /*mapped_ptr*/) {}

LamFlowGpuLayout ParseLayout(const std::string& s) {
  if (s == "nchw" || s == "NCHW") return LAMFLOW_GPU_LAYOUT_NCHW;
  if (s == "nhwc" || s == "NHWC") return LAMFLOW_GPU_LAYOUT_NHWC;
  if (s == "linear" || s == "LINEAR") return LAMFLOW_GPU_LAYOUT_LINEAR;
  return LAMFLOW_GPU_LAYOUT_UNKNOWN;
}

LamFlowGpuFormat ParseFormat(const std::string& s) {
  if (s == "tensor" || s == "TENSOR") return LAMFLOW_GPU_FORMAT_TENSOR;
  if (s == "rgb8" || s == "RGB8") return LAMFLOW_GPU_FORMAT_RGB8;
  if (s == "rgba8" || s == "RGBA8") return LAMFLOW_GPU_FORMAT_RGBA8;
  if (s == "bgr8" || s == "BGR8") return LAMFLOW_GPU_FORMAT_BGR8;
  if (s == "bgra8" || s == "BGRA8") return LAMFLOW_GPU_FORMAT_BGRA8;
  if (s == "r8" || s == "R8") return LAMFLOW_GPU_FORMAT_R8;
  if (s == "rgb_f32" || s == "RGB_F32") return LAMFLOW_GPU_FORMAT_RGB_F32;
  return LAMFLOW_GPU_FORMAT_UNKNOWN;
}

class GpuBufferFromHostKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSetBuiltin(0, LAMFLOW_TYPE_BUFFER);
    c.OutputSet<LamFlowGpuBuffer>(0);
  }

  lamflow::Status Initialize(lamflow::Context& cc) override {
    layout_ = ParseLayout(cc.OptionStr("layout", ""));
    format_ = ParseFormat(cc.OptionStr("format", ""));
    return lamflow::Status::Ok();
  }

  lamflow::Status Process(lamflow::Context& cc) override {
    lamflow::Packet input = cc.TakeInput(0);
    LamFlowBuffer buf{};
    if (!input.AsBuffer(&buf) || !buf.data) {
      return cc.Fail("GpuBufferFromHost expects a valid CPU LamFlowBuffer input");
    }
    if (buf.device != LAMFLOW_DEVICE_CPU) {
      return cc.Fail("GpuBufferFromHost requires LAMFLOW_DEVICE_CPU buffer");
    }
    if (!lamflow::BufferIsContiguous(buf)) {
      return cc.Fail("GpuBufferFromHost requires a contiguous LamFlowBuffer");
    }

    LamFlowGpuBuffer desc = lamflow::gpu::MakeDescriptor();
    desc.handle_kind = LAMFLOW_GPU_HANDLE_HOST_BUFFER;
    desc.memory_space = LAMFLOW_GPU_MEMORY_HOST_PINNED;
    desc.flags = LAMFLOW_GPU_FLAG_READONLY | LAMFLOW_GPU_FLAG_HOST_VISIBLE |
                 LAMFLOW_GPU_FLAG_HOST_COHERENT;

    const LamFlowGpuLayout resolved_layout =
        (layout_ != LAMFLOW_GPU_LAYOUT_UNKNOWN)
            ? layout_
            : (buf.ndim == 3 ? LAMFLOW_GPU_LAYOUT_NHWC : LAMFLOW_GPU_LAYOUT_NCHW);
    lamflow::gpu::SetTensorShape(desc, buf.ndim, buf.shape, buf.dtype, resolved_layout);
    if (format_ != LAMFLOW_GPU_FORMAT_UNKNOWN) {
      desc.format = static_cast<uint32_t>(format_);
    } else if (buf.ndim == 3 && buf.dtype == LAMFLOW_DTYPE_U8 && buf.shape[2] == 3) {
      desc.format = LAMFLOW_GPU_FORMAT_RGB8;
    } else if (buf.ndim == 3 && buf.dtype == LAMFLOW_DTYPE_U8 && buf.shape[2] == 4) {
      desc.format = LAMFLOW_GPU_FORMAT_RGBA8;
    }

    if (buf.ndim == 3) {
      if (resolved_layout == LAMFLOW_GPU_LAYOUT_NHWC) {
        desc.height = static_cast<uint32_t>(buf.shape[0]);
        desc.width = static_cast<uint32_t>(buf.shape[1]);
        desc.channels = static_cast<uint32_t>(buf.shape[2]);
      } else {
        desc.channels = static_cast<uint32_t>(buf.shape[0]);
        desc.height = static_cast<uint32_t>(buf.shape[1]);
        desc.width = static_cast<uint32_t>(buf.shape[2]);
      }
    } else if (buf.ndim == 4 && resolved_layout == LAMFLOW_GPU_LAYOUT_NCHW) {
      desc.channels = static_cast<uint32_t>(buf.shape[1]);
      desc.height = static_cast<uint32_t>(buf.shape[2]);
      desc.width = static_cast<uint32_t>(buf.shape[3]);
    }
    desc.plane_count = 1;
    desc.planes[0].offset = 0;
    desc.planes[0].height = desc.height;
    desc.planes[0].stride = (buf.ndim >= 2) ? static_cast<uint32_t>(buf.strides[0]) : 0;

    size_t buf_nbytes = lamflow_dtype_size(buf.dtype);
    for (int i = 0; i < buf.ndim; ++i) {
      buf_nbytes *= static_cast<size_t>(buf.shape[i]);
    }
    desc.byte_size = static_cast<uint64_t>(buf_nbytes);
    desc.handle.host_buffer.ptr = buf.data;
    desc.handle.host_buffer.size = static_cast<uint64_t>(buf_nbytes);

    BorrowedHostOwner owner;
    owner.data = buf.data;
    owner.byte_size = buf_nbytes;
    owner.packet = std::move(input);

    lamflow::Packet out = lamflow::gpu::MakePacket(
        desc, std::move(owner), [](LamFlowGpuBuffer& d, BorrowedHostOwner& o) {
          d.owner_ctx = &o;
          d.host_map = &BorrowedHostMap;
          d.host_unmap = &BorrowedHostUnmap;
        });
    cc.Emit(0, std::move(out));
    return lamflow::Status::Ok();
  }

 private:
  LamFlowGpuLayout layout_ = LAMFLOW_GPU_LAYOUT_UNKNOWN;
  LamFlowGpuFormat format_ = LAMFLOW_GPU_FORMAT_UNKNOWN;
};

class GpuBufferToHostKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSet<LamFlowGpuBuffer>(0);
    c.OutputSetBuiltin(0, LAMFLOW_TYPE_BUFFER);
  }

  lamflow::Status Process(lamflow::Context& cc) override {
    lamflow::Packet input = cc.TakeInput(0);
    const LamFlowGpuBuffer* gpu = lamflow::gpu::TryGet(input);
    if (!gpu) return cc.Fail("GpuBufferToHost expects a valid LamFlowGpuBuffer input");
    lamflow::Packet cpu = lamflow::gpu::DownloadToCpuPacket(*gpu);
    cc.Emit(0, std::move(cpu));
    return lamflow::Status::Ok();
  }
};

}  // namespace

LAMFLOW_REGISTER_GPU_BUFFER_TYPE()
LAMFLOW_REGISTER_KERNEL_AS(GpuBufferFromHostKernel, "GpuBufferFromHost")
LAMFLOW_REGISTER_KERNEL_AS(GpuBufferToHostKernel, "GpuBufferToHost")
