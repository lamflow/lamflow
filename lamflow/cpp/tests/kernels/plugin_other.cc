#include "lamflow/plugin.hpp"

namespace {

class PluginOtherKernel final : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSetBuiltin(0, LAMFLOW_TYPE_I64);
    c.OutputSetBuiltin(0, LAMFLOW_TYPE_I64);
  }

  lamflow::Status BeginRun(lamflow::Context& cc) override {
    delta_ = cc.OptionI64("delta", 1);
    return LAMFLOW_OK;
  }

  lamflow::Status Process(lamflow::Context& cc) override {
    int64_t value = 0;
    if (!cc.Input(0).AsI64(&value)) return lamflow::Status::Ok();
    const int64_t delta = cc.OptionI64("delta", delta_);
    cc.Emit(0, lamflow::Packet::FromI64(value + delta));
    cc.CounterAdd("plugin.other_values", 1);
    return lamflow::Status::Ok();
  }

 private:
  int64_t delta_ = 1;
};

}  // namespace

LAMFLOW_REGISTER_KERNEL_AS(PluginOtherKernel, "PluginOther")
LAMFLOW_DEFINE_KERNEL_PLUGIN()
