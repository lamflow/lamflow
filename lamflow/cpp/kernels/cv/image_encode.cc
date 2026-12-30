#include <cstdint>
#include <string>
#include <vector>

#include "image_buffer.hpp"
#include "image_io.hpp"
#include "../kernel_api.hpp"

namespace {
class ImageEncodeKernel : public lamflow::Kernel {
public:
  static void GetContract(lamflow::Contract &c) {
    c.InputSetBuiltin(0, LAMFLOW_TYPE_BUFFER);
    c.OutputSetBuiltin(0, LAMFLOW_TYPE_BYTES);
  }

  lamflow::Status BeginRun(lamflow::Context &cc) override {
    const char *format = nullptr;
    LAMFLOW_RET_CHECK_MSG(
        cc, cc.RequireOption("format", &format) == LAMFLOW_OK,
        "options.format missing or type mismatch (required option)");
    if (!format || !*format)
      return cc.Fail("options.format must not be empty");
    format_ = format;

    std::string error;
    if (!lamflow::detail::IsSupportedImageFormat(format_, &error)) {
      return cc.Fail(error.c_str());
    }
    if (!lamflow::detail::ParseColorOrder(cc.OptionStr("color_order", "rgb"),
                                         &color_order_, &error)) {
      return cc.Fail(error.c_str());
    }
    quality_ = cc.OptionI64("quality", 90);
    if (quality_ < 1 || quality_ > 100)
      return cc.Fail("options.quality must be in [1, 100]");
    return lamflow::Status::Ok();
  }

  lamflow::Status Process(lamflow::Context &cc) override {
    const auto &packet = cc.Input(0);
    LamFlowBuffer buffer{};
    LAMFLOW_RET_CHECK_MSG(cc, packet.AsBuffer(&buffer),
                         "ImageEncode input must be a BUFFER packet");
    lamflow::detail::ImageShape shape;
    std::vector<uint8_t> pixels;
    std::string error;
    if (!lamflow::detail::ReadImageBuffer(buffer, &shape, &pixels, &error)) {
      return cc.Fail(("ImageEncode: " + error).c_str());
    }
    std::vector<uint8_t> encoded;
    if (!lamflow::detail::EncodeImage(pixels.data(), shape.width, shape.height,
                                     shape.channels, color_order_,
                                     static_cast<int>(quality_), format_,
                                     &encoded, &error)) {
      return cc.Fail(("ImageEncode: " + error).c_str());
    }

    cc.CounterAdd("images_encoded");
    cc.Emit(0, lamflow::Packet::FromBytes(encoded.data(), encoded.size())
                   .At(cc.InputTimestamp()));
    return lamflow::Status::Ok();
  }

private:
  std::string format_;
  lamflow::detail::ColorOrder color_order_ = lamflow::detail::ColorOrder::kRgb;
  int64_t quality_ = 90;
};
} // namespace

namespace {
lamflow::KernelRegistration<ImageEncodeKernel> g_register_ImageEncodeKernel("ImageEncode");
}  // namespace
