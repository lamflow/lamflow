// cv_test_kernels.hpp —— CV 操作**测试专用**算子(链 OpenCV;引擎本身一行 CV 都不含,ADR #14)。
//
// 用 OpenCV adapter 把 LamFlowBuffer 当 cv::Mat 处理,演示「一个真正的 OpenCV C++ 算子」。
// 注册名一律带 `Test` 后缀,表明是测试专用、不与内置算子/用户算子混淆。
//
// 只依赖 flow.hpp(C++ 糖层)+ lamflow/opencv.hpp(可选 adapter)+ OpenCV。header-only,便于
// 被 C++ 图测试直接 include;将来若要从 Python 以插件方式加载,同一头也可复用。
#ifndef LAMFLOW_CPP_TESTS_CV_TEST_KERNELS_HPP_
#define LAMFLOW_CPP_TESTS_CV_TEST_KERNELS_HPP_

#include "lamflow/flow.hpp"
#include "lamflow/opencv.hpp"

namespace lamflow_test {

// 把输入图像取反(255 - x):最小但**真实**的 OpenCV 操作(cv::bitwise_not)。
// 取反是可逆的,便于断言:对同一张图跑两次应回到原图。
class CvInvertTestKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSetAny(0);
    c.OutputSetAny(0);
  }
  lamflow::Status Process(lamflow::Context& cc) override {
    lamflow::Packet p = cc.TakeInput(0);  // 取走 → 独占,CoW 零拷贝
    cv::Mat m;
    if (LamFlowStatus st = lamflow::CvMutable(p, &m)) return st;  // LamFlowBuffer → 可写 cv::Mat
    cv::bitwise_not(m, m);                                      // OpenCV 就地取反
    cc.Emit(0, std::move(p));
    return lamflow::Status::Ok();
  }
};

// 注册所有 CV 测试算子。名字带 `Test` 后缀,避免与内置/用户算子撞名。
inline void RegisterCvTestKernels() {
  lamflow_register_kernel("CvInvertTest", lamflow::KernelAdapter<CvInvertTestKernel>::vtable(),
                         nullptr);
}

}  // namespace lamflow_test

#endif  // LAMFLOW_CPP_TESTS_CV_TEST_KERNELS_HPP_
