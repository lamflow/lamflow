#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "image_buffer.hpp"
#include "image_geometry.hpp"
#include "../kernel_api.hpp"

namespace {
class FlipKernel : public lamflow::Kernel {
public:
  static void GetContract(lamflow::Contract &c) {
    c.InputSetBuiltin(0, LAMFLOW_TYPE_BUFFER);
    c.OutputSetBuiltin(0, LAMFLOW_TYPE_BUFFER);
  }

  lamflow::Status BeginRun(lamflow::Context &cc) override {
    const std::string axis = cc.OptionStr("axis", "horizontal");
    if (axis == "horizontal") {
      horizontal_ = true;
    } else if (axis == "vertical") {
      horizontal_ = false;
    } else {
      return cc.Fail("options.axis must be 'horizontal' or 'vertical'");
    }
    return lamflow::Status::Ok();
  }

  lamflow::Status Process(lamflow::Context &cc) override {
    const auto &packet = cc.Input(0);
    LamFlowBuffer buffer{};
    LAMFLOW_RET_CHECK_MSG(cc, packet.AsBuffer(&buffer),
                         "FlipKernel input must be a BUFFER packet");
    lamflow::detail::ImageShape shape;
    std::vector<uint8_t> pixels;
    std::string error;
    if (!lamflow::detail::ReadImageBuffer(buffer, &shape, &pixels, &error)) {
      return cc.Fail(("FlipKernel: " + error).c_str());
    }
    std::vector<uint8_t> flipped;
    if (!lamflow::detail::FlipImage(pixels.data(), shape.width, shape.height,
                                   shape.channels, horizontal_, &flipped,
                                   &error)) {
      return cc.Fail(("FlipKernel: " + error).c_str());
    }
    LamFlowBuffer output{};
    lamflow::Packet result = lamflow::detail::NewImagePacket(shape, &output);
    if (result.IsEmpty())
      return cc.Fail(lamflow_last_error());
    std::memcpy(output.data, flipped.data(), flipped.size());
    cc.CounterAdd("images_flipped");
    cc.Emit(0, std::move(result).At(cc.InputTimestamp()));
    return lamflow::Status::Ok();
  }

private:
  bool horizontal_ = true;
};
} // namespace

namespace {
lamflow::KernelRegistration<FlipKernel> g_register_FlipKernel("FlipKernel");
}  // namespace
