#include "lamflow/plugin.hpp"

#include <cstdint>

namespace {

class SdkSmokeScaleKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSetBuiltin(0, LAMFLOW_TYPE_I64);
    c.OutputSetBuiltin(0, LAMFLOW_TYPE_I64);
  }

  lamflow::Status Initialize(lamflow::Context& cc) override {
    factor_ = cc.OptionI64("factor", 2);
    return lamflow::Status::Ok();
  }

  lamflow::Status Process(lamflow::Context& cc) override {
    int64_t value = 0;
    LAMFLOW_RET_CHECK_MSG(cc, cc.Input(0).AsI64(&value), "expected I64 input");
    cc.Emit(0, lamflow::Packet::FromI64(value * factor_));
    return lamflow::Status::Ok();
  }

 private:
  int64_t factor_ = 2;
};

}  // namespace

LAMFLOW_REGISTER_KERNEL_AS(SdkSmokeScaleKernel, "SdkSmokeScale")
LAMFLOW_DEFINE_KERNEL_PLUGIN()
