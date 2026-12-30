// invert.cc —— 原地改写:CoW 省拷贝路径示范。TakeInput 取走输入后 MakeMutableBuffer,
// 连续且独占时零拷贝就地取反;被共享或带非连续 strides 时才复制,保证不污染其它分支。
#include <cstdint>

#include "kernel_api.hpp"

#include "buffer_util.hpp"

namespace {
class InvertKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSetAny(0);
    c.OutputSetAny(0);
  }
  lamflow::Status Process(lamflow::Context& cc) override {
    // 关键第一步:把包从输入槽**取走**。否则上下文仍持一份引用,CoW 必然复制。
    lamflow::Packet p = cc.TakeInput(0);
    LamFlowBuffer src{};
    if (!p.AsBuffer(&src)) return LAMFLOW_ERR_INVALID_ARG;
    if (!lamflow_bufutil::is_cpu_buffer(src)) return LAMFLOW_ERR_INVALID_ARG;
    if (src.dtype != LAMFLOW_DTYPE_U8 || src.ndim < 2 || src.ndim > LAMFLOW_MAX_DIMS)
      return LAMFLOW_ERR_INVALID_ARG;
    int64_t count = 0;
    if (!lamflow_bufutil::elem_count(src, &count) ||
        !lamflow_bufutil::has_data_for_count(src, count))
      return LAMFLOW_ERR_INVALID_ARG;

    // MakeMutableBuffer preserves external strides for an exclusive writable
    // adoption.  A contiguous-only loop would then read/write the wrong
    // addresses (and can overrun broadcast or padded views), so materialize a
    // contiguous engine buffer first.  Contiguous inputs keep the zero-copy
    // path; copies also give overlapping/broadcast elements distinct storage.
    LamFlowBuffer buf{};
    if (!lamflow::BufferIsContiguous(src)) {
      // Keep a second payload reference alive so MakeMutableBuffer takes its
      // copy-on-write materialization path.  Replacing the Packet with a new
      // one would preserve the bytes but silently drop its metadata.
      lamflow::Packet shared = p.Clone();
      if (LamFlowStatus st = p.MakeMutableBuffer(&buf)) return st;
    } else {
      if (LamFlowStatus st = p.MakeMutableBuffer(&buf)) return st;
    }
    if (!lamflow::BufferIsContiguous(buf)) return LAMFLOW_ERR_INVALID_ARG;
    if (!lamflow_bufutil::is_cpu_buffer(buf)) return LAMFLOW_ERR_INVALID_ARG;

    if (!lamflow_bufutil::elem_count(buf, &count) ||
        !lamflow_bufutil::has_data_for_count(buf, count))
      return LAMFLOW_ERR_INVALID_ARG;
    auto* bytes = static_cast<uint8_t*>(buf.data);
    for (int64_t i = 0; i < count; ++i)
      bytes[static_cast<size_t>(i)] = static_cast<uint8_t>(255 - bytes[static_cast<size_t>(i)]);
    cc.Emit(0, std::move(p));
    return lamflow::Status::Ok();
  }
};
}  // namespace

namespace {
lamflow::KernelRegistration<InvertKernel> g_register_InvertKernel("InvertKernel");
}  // namespace
