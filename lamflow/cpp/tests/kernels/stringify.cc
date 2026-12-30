// stringify.cc —— 类型转换:int64 输入 -> UTF-8 字符串输出(异类型输入输出示范)。
#include <string>

#include "lamflow/flow.hpp"

namespace {
class StringifyKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSetBuiltin(0, LAMFLOW_TYPE_I64);
    c.OutputSetBuiltin(0, LAMFLOW_TYPE_STR);
  }
  lamflow::Status Process(lamflow::Context& cc) override {
    int64_t v = 0;
    LAMFLOW_RET_CHECK_MSG(cc, cc.Input(0).AsI64(&v), "input is not an integer packet");
    cc.Emit(0, lamflow::Packet::FromStr(std::to_string(v).c_str()));
    return lamflow::Status::Ok();
  }
};
}  // namespace

LAMFLOW_REGISTER_KERNEL(StringifyKernel)
