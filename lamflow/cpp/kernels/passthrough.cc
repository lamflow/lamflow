// passthrough.cc —— 零拷贝直通:把输入原样转发到输出(复用同一 payload,不拷贝)。
#include "kernel_api.hpp"

namespace {
class PassThroughKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSetAny(0);
    c.OutputSetAny(0);
  }
  lamflow::Status Process(lamflow::Context& cc) override {
    cc.Forward(0, 0);  // 复用同一 payload,不拷贝
    return lamflow::Status::Ok();
  }
};
}  // namespace

namespace {
lamflow::KernelRegistration<PassThroughKernel> g_register_PassThroughKernel("PassThroughKernel");
}  // namespace
