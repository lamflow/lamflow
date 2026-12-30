#include <cstdint>
#include <cstring>
#include <string>

#include "image_io.hpp"
#include "../kernel_api.hpp"

namespace {
class ImageReadKernel : public lamflow::Kernel {
public:
  static void GetContract(lamflow::Contract &c) {
    if (c.NumInputs() != 0)
      c.InputSetBuiltin(0, LAMFLOW_TYPE_STR);
    c.OutputSetBuiltin(0, LAMFLOW_TYPE_BUFFER);
  }

  lamflow::Status BeginRun(lamflow::Context &cc) override {
    const char *value = cc.OptionStr("color_order", "rgb");
    std::string error;
    if (!lamflow::detail::ParseColorOrder(value, &color_order_, &error)) {
      return cc.Fail(error.c_str());
    }

    source_mode_ = cc.NumInputs() == 0;
    if (cc.NumInputs() > 1)
      return cc.Fail("ImageRead accepts at most one input port");
    if (source_mode_) {
      if (!cc.HasOption("path"))
        return cc.Fail("ImageRead source mode requires options.path");
      const char *path = nullptr;
      if (cc.RequireOption("path", &path) != LAMFLOW_OK)
        return cc.Fail("ImageRead options.path must be a string");
      if (!path || !*path)
        return cc.Fail("ImageRead source path must not be empty");
      source_path_ = path;
    } else if (cc.HasOption("path")) {
      return cc.Fail("ImageRead options.path is only valid in source mode "
                     "(zero input ports)");
    }
    return lamflow::Status::Ok();
  }

  lamflow::Status Process(lamflow::Context &cc) override {
    const char *path = source_path_.c_str();
    if (!source_mode_) {
      LAMFLOW_RET_CHECK_MSG(cc, cc.Input(0).AsStr(&path),
                           "ImageRead input must be a string path");
      if (!path || !*path)
        return cc.Fail("ImageRead input path must not be empty");
    }

    lamflow::detail::DecodedImage image;
    std::string error;
    if (!lamflow::detail::ReadImage(path, color_order_, &image, &error)) {
      return cc.Fail(("ImageRead: " + error).c_str());
    }

    int64_t shape[3]{image.height, image.width, image.channels};
    const int32_t ndim = image.channels == 1 ? 2 : 3;
    LamFlowBuffer output{};
    lamflow::Packet packet =
        lamflow::Packet::NewBuffer(ndim, shape, LAMFLOW_DTYPE_U8, &output);
    if (packet.IsEmpty())
      return cc.Fail(lamflow_last_error());
    std::memcpy(output.data, image.pixels.data(), image.pixels.size());
    cc.CounterAdd("images_read");
    cc.Emit(0, std::move(packet));
    if (source_mode_)
      cc.SourceDone();
    return lamflow::Status::Ok();
  }

private:
  lamflow::detail::ColorOrder color_order_ = lamflow::detail::ColorOrder::kRgb;
  bool source_mode_ = false;
  std::string source_path_;
};
} // namespace

namespace {
lamflow::KernelRegistration<ImageReadKernel> g_register_ImageReadKernel("ImageRead");
}  // namespace
