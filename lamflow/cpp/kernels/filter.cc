// filter.cc —— 条件过滤:>= threshold 才转发;丢弃时必须推进时间戳边界,否则下游会一直等。
#include "kernel_api.hpp"

#include "integer_util.hpp"

namespace {
class FilterKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSetBuiltin(0, LAMFLOW_TYPE_I64);
    c.OutputSetBuiltin(0, LAMFLOW_TYPE_I64);
  }
  lamflow::Status BeginRun(lamflow::Context& cc) override {
    threshold_ = cc.OptionI64("threshold", 0);
    return lamflow::Status::Ok();
  }
  lamflow::Status OnOptionsUpdated(lamflow::Context& cc) override {
    threshold_ = cc.OptionI64("threshold", 0);
    return lamflow::Status::Ok();
  }
  lamflow::Status Process(lamflow::Context& cc) override {
    int64_t v = 0;
    LAMFLOW_RET_CHECK_MSG(cc, cc.Input(0).AsI64(&v), "input is not an integer packet");
    if (v >= threshold_) {
      cc.Forward(0, 0);
    } else {
      // 丢弃该包。必须告知下游「此刻之前不会再有数据」,否则下游会一直等。
      int64_t next_bound = 0;
      LAMFLOW_RET_CHECK_MSG(cc,
                           lamflow_numeric::checked_add_i64(cc.InputTimestamp(), 1, next_bound),
                           "timestamp bound overflow");
      cc.SetNextTimestampBound(0, next_bound);
    }
    return lamflow::Status::Ok();
  }

 private:
  int64_t threshold_ = 0;
};
}  // namespace

namespace {
lamflow::KernelRegistration<FilterKernel> g_register_FilterKernel("FilterKernel");
}  // namespace
