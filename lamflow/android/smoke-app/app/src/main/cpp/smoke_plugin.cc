#include <cstdint>
#include <lamflow/plugin.hpp>

namespace {

class SmokePluginDouble final : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSetBuiltin(0, LAMFLOW_TYPE_I64);
    c.OutputSetBuiltin(0, LAMFLOW_TYPE_I64);
  }

  lamflow::Status BeginRun(lamflow::Context& cc) override {
    return LoadOptions(cc);
  }

  lamflow::Status OnOptionsUpdated(lamflow::Context& cc) override {
    return LoadOptions(cc);
  }

  lamflow::Status Process(lamflow::Context& cc) override {
    if (cc.InputIsEmpty(0)) return LAMFLOW_OK;
    int64_t v = 0;
    if (!cc.Input(0).AsI64(&v)) {
      return cc.Fail("SmokePluginDouble expects i64 input");
    }
    cc.Emit(0, lamflow::Packet::FromI64(v * multiplier_).At(cc.InputTimestamp()));
    return LAMFLOW_OK;
  }

 private:
  lamflow::Status LoadOptions(lamflow::Context& cc) {
    const int64_t next = cc.OptionI64("multiplier", 2);
    if (next <= 0) {
      return cc.Fail("multiplier must be > 0");
    }
    multiplier_ = next;
    return LAMFLOW_OK;
  }

  int64_t multiplier_ = 2;
};

LAMFLOW_REGISTER_KERNEL(SmokePluginDouble);

}  // namespace

LAMFLOW_DEFINE_KERNEL_PLUGIN()
