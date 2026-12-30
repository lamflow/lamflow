#include "lamflow/plugin.hpp"

namespace {

class PluginExtraSource final : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& cc) {
    cc.OutputSet<int64_t>(0);
    cc.OutputSetBuiltin(0, LAMFLOW_TYPE_I64);
  }

  lamflow::Status BeginRun(lamflow::Context&) override { return lamflow::Status::Ok(); }

  lamflow::Status Process(lamflow::Context& cc) override {
    cc.Emit(0, lamflow::Packet::FromI64(7).At(0));
    cc.SourceDone();
    return lamflow::Status::Ok();
  }
};

LAMFLOW_REGISTER_KERNEL_AS(PluginExtraSource, "PluginExtraSource");

}  // namespace
