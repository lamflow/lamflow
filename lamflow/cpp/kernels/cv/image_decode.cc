#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "image_buffer.hpp"
#include "image_io.hpp"
#include "../kernel_api.hpp"

namespace {
class ImageDecodeKernel : public lamflow::Kernel {
public:
  static void GetContract(lamflow::Contract &c) {
    c.InputSetBuiltin(0, LAMFLOW_TYPE_BYTES);
    c.OutputSetBuiltin(0, LAMFLOW_TYPE_BUFFER);
  }

  lamflow::Status BeginRun(lamflow::Context &cc) override {
    std::string error;
    if (!lamflow::detail::ParseColorOrder(cc.OptionStr("color_order", "rgb"),
                                         &color_order_, &error)) {
      return cc.Fail(error.c_str());
    }
    return lamflow::Status::Ok();
  }

  lamflow::Status Process(lamflow::Context &cc) override {
    const auto &packet = cc.Input(0);
    const void *raw_bytes = nullptr;
    size_t size = 0;
    LAMFLOW_RET_CHECK_MSG(cc, packet.AsBytes(&raw_bytes, &size),
                         "ImageDecode input must be a BYTES packet");
    const auto *bytes = static_cast<const uint8_t *>(raw_bytes);
    lamflow::detail::DecodedImage image;
    std::string error;
    if (!lamflow::detail::DecodeImage(bytes, size, color_order_, &image,
                                     &error)) {
      return cc.Fail(("ImageDecode: " + error).c_str());
    }
    lamflow::detail::ImageShape shape{image.width, image.height, image.channels};
    LamFlowBuffer output{};
    lamflow::Packet decoded = lamflow::detail::NewImagePacket(shape, &output);
    if (decoded.IsEmpty())
      return cc.Fail(lamflow_last_error());
    std::memcpy(output.data, image.pixels.data(), image.pixels.size());

    cc.CounterAdd("images_decoded");
    cc.Emit(0, std::move(decoded).At(cc.InputTimestamp()));
    return lamflow::Status::Ok();
  }

private:
  lamflow::detail::ColorOrder color_order_ = lamflow::detail::ColorOrder::kRgb;
};
} // namespace

namespace {
lamflow::KernelRegistration<ImageDecodeKernel> g_register_ImageDecodeKernel("ImageDecode");
}  // namespace
