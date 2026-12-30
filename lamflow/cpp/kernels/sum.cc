// sum.cc —— 有状态累加:跨包保持 total,正常 EndRun 时在流尾单包位置吐出总和。
#include "kernel_api.hpp"

#include "integer_util.hpp"

namespace {
class SumKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSetBuiltin(0, LAMFLOW_TYPE_I64);
    c.OutputSetBuiltin(0, LAMFLOW_TYPE_I64);
  }
  lamflow::Status BeginRun(lamflow::Context&) override {
    total_ = 0;
    return lamflow::Status::Ok();
  }
  lamflow::Status Process(lamflow::Context& cc) override {
    int64_t v = 0;
    if (cc.Input(0).AsI64(&v)) {
      LAMFLOW_RET_CHECK_MSG(cc, lamflow_numeric::checked_add_i64(total_, v, total_),
                           "integer addition overflow");
    }
    return lamflow::Status::Ok();  // 中途不产出
  }
  lamflow::Status EndRun(lamflow::Context& cc) override {
    // 只有正常完成的流才发布汇总;错误/取消时部分总和不能伪装成最终结果。
    if (cc.TerminationKind() == LAMFLOW_TERMINATION_KIND_NORMAL) {
      cc.Emit(0, lamflow::Packet::FromI64(total_).At(LAMFLOW_TS_POST_STREAM));
    }
    return lamflow::Status::Ok();
  }

 private:
  int64_t total_ = 0;
};
}  // namespace

namespace {
lamflow::KernelRegistration<SumKernel> g_register_SumKernel("SumKernel");
}  // namespace
