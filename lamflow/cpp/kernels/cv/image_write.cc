#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "image_buffer.hpp"
#include "image_io.hpp"
#include "../kernel_api.hpp"

namespace {
class ImageWriteKernel : public lamflow::Kernel {
public:
  static void GetContract(lamflow::Contract &c) {
    c.InputSetBuiltin(0, LAMFLOW_TYPE_BUFFER);
    c.OutputSetBuiltin(0, LAMFLOW_TYPE_BUFFER);
  }

  lamflow::Status BeginRun(lamflow::Context &cc) override {
    const char *path = nullptr;
    LAMFLOW_RET_CHECK_MSG(
        cc, cc.RequireOption("path", &path) == LAMFLOW_OK,
        "options.path missing or type mismatch (required option)");
    if (!path || !*path)
      return cc.Fail("options.path must not be empty");
    path_ = path;
    if (!lamflow::detail::HasSupportedImageExtension(path_)) {
      return cc.Fail("options.path must end in .png, .jpg, or .jpeg");
    }

    std::string error;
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
    lamflow::Packet packet = cc.TakeInput(0);
    LamFlowBuffer buffer{};
    LAMFLOW_RET_CHECK_MSG(cc, packet.AsBuffer(&buffer),
                         "ImageWrite input must be a BUFFER packet");
    lamflow::detail::ImageShape shape;
    std::vector<uint8_t> pixels;
    std::string error;
    if (!lamflow::detail::ReadImageBuffer(buffer, &shape, &pixels, &error)) {
      return cc.Fail(("ImageWrite: " + error).c_str());
    }
    if (!lamflow::detail::WriteImage(path_, pixels.data(), shape.width,
                                    shape.height, shape.channels, color_order_,
                                    static_cast<int>(quality_), &error)) {
      return cc.Fail(("ImageWrite: " + error).c_str());
    }

    cc.CounterAdd("images_written");
    cc.Emit(0, std::move(packet));
    return lamflow::Status::Ok();
  }

private:
  std::string path_;
  lamflow::detail::ColorOrder color_order_ = lamflow::detail::ColorOrder::kRgb;
  int64_t quality_ = 90;
};
} // namespace

namespace {
lamflow::KernelRegistration<ImageWriteKernel> g_register_ImageWriteKernel("ImageWrite");
}  // namespace
