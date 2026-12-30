// cast.cc —— dtype 转换:输出 = 输入按 options.dtype 重新量化(如 u8 → f32)。
// BUFFER 数值算子:读输入(任意受支持 dtype)统一走 double,再写成目标 dtype(整型 clamp+round)。
#include "kernel_api.hpp"

#include "buffer_util.hpp"
namespace {
class CastKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSetBuiltin(0, LAMFLOW_TYPE_BUFFER);
    c.OutputSetBuiltin(0, LAMFLOW_TYPE_BUFFER);
  }
  lamflow::Status BeginRun(lamflow::Context& cc) override {
    out_dt_ = lamflow_bufutil::dtype_from_name(cc.OptionStr("dtype", "f32"));
    LAMFLOW_RET_CHECK_MSG(cc, out_dt_ >= 0,
                         "options.dtype unknown/unsupported (u8/i8/u16/i16/i32/i64/f16/f32/f64)");
    return lamflow::Status::Ok();
  }
  lamflow::Status Process(lamflow::Context& cc) override {
    LamFlowBuffer in{};
    // 用 LAMFLOW_RET_CHECK_MSG:失败时自动带上表达式与 file:line,定位不靠猜。
    LAMFLOW_RET_CHECK_MSG(cc, cc.Input(0).AsBuffer(&in), "input is not a buffer");
    LAMFLOW_RET_CHECK_MSG(cc, lamflow_bufutil::is_cpu_buffer(in),
                         "input buffer must be CPU-backed");
    LAMFLOW_RET_CHECK_MSG(cc, lamflow_bufutil::is_math_dtype(in.dtype),
                         "input dtype is not a supported numeric dtype");
    LAMFLOW_RET_CHECK_MSG(cc, lamflow_bufutil::is_contiguous(in), "input buffer must be contiguous");
    int64_t n = 0;
    LAMFLOW_RET_CHECK_MSG(cc, lamflow_bufutil::elem_count(in, &n),
                         "input buffer shape is invalid or overflows");
    LAMFLOW_RET_CHECK_MSG(cc, lamflow_bufutil::has_data_for_count(in, n),
                         "input buffer data must be non-null for a non-empty view");

    LamFlowBuffer out{};
    lamflow::Packet p = lamflow::Packet::NewBuffer(in.ndim, in.shape, out_dt_, &out);
    LAMFLOW_RET_CHECK_MSG(cc, !p.IsEmpty(), "failed to allocate output buffer");
    const size_t is = lamflow_dtype_size(in.dtype), os = lamflow_dtype_size(out_dt_);
    const auto* src = static_cast<const uint8_t*>(in.data);
    auto* dst = static_cast<uint8_t*>(out.data);
    for (int64_t i = 0; i < n; ++i) {
      lamflow_bufutil::write_f64(dst + i * os, out_dt_,
                                lamflow_bufutil::read_f64(src + i * is, in.dtype));
    }
    cc.Emit(0, std::move(p));
    return lamflow::Status::Ok();
  }

 private:
  int32_t out_dt_ = LAMFLOW_DTYPE_F32;
};
}  // namespace

namespace {
lamflow::KernelRegistration<CastKernel> g_register_CastKernel("CastKernel");
}  // namespace
