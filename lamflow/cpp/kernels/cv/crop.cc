#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "image_buffer.hpp"
#include "image_geometry.hpp"
#include "../kernel_api.hpp"

namespace {
class CropKernel : public lamflow::Kernel {
public:
  static void GetContract(lamflow::Contract &c) {
    c.InputSetBuiltin(0, LAMFLOW_TYPE_BUFFER);
    c.OutputSetBuiltin(0, LAMFLOW_TYPE_BUFFER);
  }

  lamflow::Status BeginRun(lamflow::Context &cc) override {
    return LoadOptions(cc);
  }

  lamflow::Status OnOptionsUpdated(lamflow::Context &cc) override {
    return LoadOptions(cc);
  }

  lamflow::Status Process(lamflow::Context &cc) override {
    const auto &packet = cc.Input(0);
    LamFlowBuffer buffer{};
    LAMFLOW_RET_CHECK_MSG(cc, packet.AsBuffer(&buffer),
                         "CropKernel input must be a BUFFER packet");
    lamflow::detail::ImageShape shape;
    std::vector<uint8_t> pixels;
    std::string error;
    if (!lamflow::detail::ReadImageBuffer(buffer, &shape, &pixels, &error)) {
      return cc.Fail(("CropKernel: " + error).c_str());
    }
    if (x_ > shape.width || y_ > shape.height || width_ > shape.width - x_ ||
        height_ > shape.height - y_) {
      return cc.Fail("crop rectangle is outside the source image");
    }
    std::vector<uint8_t> cropped;
    if (!lamflow::detail::CropImage(
            pixels.data(), shape.width, shape.height, shape.channels,
            static_cast<int>(x_), static_cast<int>(y_),
            static_cast<int>(width_), static_cast<int>(height_), &cropped,
            &error)) {
      return cc.Fail(("CropKernel: " + error).c_str());
    }
    lamflow::detail::ImageShape output_shape{
        static_cast<int>(width_), static_cast<int>(height_), shape.channels};
    LamFlowBuffer output{};
    lamflow::Packet result =
        lamflow::detail::NewImagePacket(output_shape, &output);
    if (result.IsEmpty())
      return cc.Fail(lamflow_last_error());
    std::memcpy(output.data, cropped.data(), cropped.size());
    cc.CounterAdd("images_cropped");
    cc.Emit(0, std::move(result).At(cc.InputTimestamp()));
    return lamflow::Status::Ok();
  }

private:
  lamflow::Status LoadOptions(lamflow::Context &cc) {
    int64_t next_width = 0;
    int64_t next_height = 0;
    LAMFLOW_RET_CHECK_MSG(
        cc, cc.RequireOption("width", &next_width) == LAMFLOW_OK,
        "options.width missing or type mismatch (required option)");
    LAMFLOW_RET_CHECK_MSG(
        cc, cc.RequireOption("height", &next_height) == LAMFLOW_OK,
        "options.height missing or type mismatch (required option)");
    const int64_t next_x = cc.OptionI64("x", 0);
    const int64_t next_y = cc.OptionI64("y", 0);
    if (next_x < 0 || next_y < 0 || next_width <= 0 || next_height <= 0) {
      return cc.Fail(
          "crop x/y must be non-negative and width/height must be positive");
    }
    x_ = next_x;
    y_ = next_y;
    width_ = next_width;
    height_ = next_height;
    return lamflow::Status::Ok();
  }

  int64_t x_ = 0;
  int64_t y_ = 0;
  int64_t width_ = 0;
  int64_t height_ = 0;
};
} // namespace

namespace {
lamflow::KernelRegistration<CropKernel> g_register_CropKernel("CropKernel");
}  // namespace
