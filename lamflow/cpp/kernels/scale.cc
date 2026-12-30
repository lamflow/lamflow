// scale.cc —— 参数化数值变换:读 options.factor,输出 输入×factor(示范读参数 + 类型声明)。
#include "kernel_api.hpp"

#include "integer_util.hpp"

namespace {
class ScaleKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSetBuiltin(0, LAMFLOW_TYPE_I64);
    c.OutputSetBuiltin(0, LAMFLOW_TYPE_I64);
  }
  lamflow::Status BeginRun(lamflow::Context& cc) override {
    factor_ = cc.OptionI64("factor", 1);
    return lamflow::Status::Ok();
  }
  lamflow::Status OnOptionsUpdated(lamflow::Context& cc) override {
    factor_ = cc.OptionI64("factor", 1);
    return lamflow::Status::Ok();
  }
  lamflow::Status Process(lamflow::Context& cc) override {
    int64_t v = 0;
    LAMFLOW_RET_CHECK_MSG(cc, cc.Input(0).AsI64(&v), "input is not an integer packet");
    int64_t result = 0;
    LAMFLOW_RET_CHECK_MSG(cc, lamflow_numeric::checked_mul_i64(v, factor_, result),
                         "integer multiplication overflow");
    cc.Emit(0, lamflow::Packet::FromI64(result));
    return lamflow::Status::Ok();
  }

 private:
  int64_t factor_ = 1;
};
}  // namespace

namespace {
lamflow::KernelRegistration<ScaleKernel> g_register_ScaleKernel("ScaleKernel");
}  // namespace
