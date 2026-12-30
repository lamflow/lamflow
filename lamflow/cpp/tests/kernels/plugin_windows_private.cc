#include "lamflow/plugin.hpp"

extern "C" int lamflow_windows_private_dep_value();

namespace {

class WindowsPrivateValueKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& contract) {
    contract.OutputSetBuiltin(0, LAMFLOW_TYPE_I64);
  }

  lamflow::Status Process(lamflow::Context& cc) override {
    cc.Emit(0, lamflow::Packet::FromI64(lamflow_windows_private_dep_value()).At(0));
    cc.SourceDone();
    return lamflow::Status::Ok();
  }
};

}  // namespace

LAMFLOW_REGISTER_KERNEL_AS(WindowsPrivateValueKernel, "WindowsPrivateValue")
LAMFLOW_DEFINE_KERNEL_PLUGIN()
