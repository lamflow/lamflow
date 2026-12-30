// clamp.cc —— 逐元素钳位:输出 = clamp(输入, min, max)。dtype 不变。
// options: min(默认 -inf)、max(默认 +inf)—— 只设一侧即单侧钳位。
#include <limits>

#include "kernel_api.hpp"

#include "buffer_util.hpp"
namespace {
class ClampKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSetBuiltin(0, LAMFLOW_TYPE_BUFFER);
    c.OutputSetBuiltin(0, LAMFLOW_TYPE_BUFFER);
  }
  lamflow::Status BeginRun(lamflow::Context& cc) override {
    return LoadOptions(cc);
  }
  lamflow::Status OnOptionsUpdated(lamflow::Context& cc) override {
    return LoadOptions(cc);
  }
  lamflow::Status Process(lamflow::Context& cc) override {
    LamFlowBuffer in{};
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
    lamflow::Packet p = lamflow::Packet::NewBuffer(in.ndim, in.shape, in.dtype, &out);
    LAMFLOW_RET_CHECK_MSG(cc, !p.IsEmpty(), "failed to allocate output buffer");
    const size_t es = lamflow_dtype_size(in.dtype);
    const auto* src = static_cast<const uint8_t*>(in.data);
    auto* dst = static_cast<uint8_t*>(out.data);
    for (int64_t i = 0; i < n; ++i) {
      double v = lamflow_bufutil::read_f64(src + i * es, in.dtype);
      if (v < min_) v = min_;
      if (v > max_) v = max_;
      lamflow_bufutil::write_f64(dst + i * es, in.dtype, v);
    }
    cc.Emit(0, std::move(p));
    return lamflow::Status::Ok();
  }

 private:
  lamflow::Status LoadOptions(lamflow::Context& cc) {
    const double next_min = cc.OptionF64("min", -std::numeric_limits<double>::infinity());
    const double next_max = cc.OptionF64("max", std::numeric_limits<double>::infinity());
    if (next_min > next_max) {
      return cc.Fail("clamp options.min must be <= options.max");
    }
    min_ = next_min;
    max_ = next_max;
    return lamflow::Status::Ok();
  }
  double min_ = 0.0, max_ = 0.0;
};
}  // namespace

namespace {
lamflow::KernelRegistration<ClampKernel> g_register_ClampKernel("ClampKernel");
}  // namespace
