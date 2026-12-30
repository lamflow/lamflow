// split.cc —— 扇出:1 进 N 出,把同一输入 Forward 到每个输出口(共享同一 payload)。
#include "kernel_api.hpp"

namespace {
class SplitKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSetAny(0);
    for (size_t i = 0; i < c.NumOutputs(); ++i) c.OutputSetAny(i);
  }
  lamflow::Status Process(lamflow::Context& cc) override {
    for (size_t i = 0; i < cc.NumOutputs(); ++i) cc.Forward(0, i);  // 共享同一 payload
    return lamflow::Status::Ok();
  }
};
}  // namespace

namespace {
lamflow::KernelRegistration<SplitKernel> g_register_SplitKernel("SplitKernel");
}  // namespace
