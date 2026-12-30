// reduce.cc —— 全缓冲归约成一个标量:sum / mean / min / max。演示 buffer → 标量(输出 F64)。
#include <cstring>
#include <limits>

#include "kernel_api.hpp"

#include "buffer_util.hpp"
namespace {
class ReduceKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSetBuiltin(0, LAMFLOW_TYPE_BUFFER);
    c.OutputSetBuiltin(0, LAMFLOW_TYPE_F64);
  }
  lamflow::Status BeginRun(lamflow::Context& cc) override {
    const char* op = cc.OptionStr("op", "mean");
    if (!std::strcmp(op, "sum")) {
      op_ = Op::Sum;
    } else if (!std::strcmp(op, "mean")) {
      op_ = Op::Mean;
    } else if (!std::strcmp(op, "min")) {
      op_ = Op::Min;
    } else if (!std::strcmp(op, "max")) {
      op_ = Op::Max;
    } else {
      return cc.Fail("options.op must be one of sum/mean/min/max");
    }
    return lamflow::Status::Ok();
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
    const size_t es = lamflow_dtype_size(in.dtype);
    const auto* src = static_cast<const uint8_t*>(in.data);
    double acc = 0.0;
    double mn = std::numeric_limits<double>::infinity();
    double mx = -std::numeric_limits<double>::infinity();
    for (int64_t i = 0; i < n; ++i) {
      const double v = lamflow_bufutil::read_f64(src + i * es, in.dtype);
      acc += v;
      if (v < mn) mn = v;
      if (v > mx) mx = v;
    }
    double r = 0.0;
    if (n > 0) {
      switch (op_) {
        case Op::Sum: r = acc; break;
        case Op::Mean: r = acc / static_cast<double>(n); break;
        case Op::Min: r = mn; break;
        case Op::Max: r = mx; break;
      }
    }
    cc.Emit(0, lamflow::Packet::FromF64(r));
    return lamflow::Status::Ok();
  }

 private:
  enum class Op { Sum, Mean, Min, Max } op_ = Op::Mean;
};
}  // namespace

namespace {
lamflow::KernelRegistration<ReduceKernel> g_register_ReduceKernel("ReduceKernel");
}  // namespace
