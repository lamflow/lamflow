#include <cstdint>
#include <filesystem>
#include <limits>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "image_buffer.hpp"
#include "image_io.hpp"
#include "image_sequence.hpp"
#include "../kernel_api.hpp"

namespace {
class ImageSequenceWriteKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract &c) {
    c.InputSetBuiltin(0, LAMFLOW_TYPE_BUFFER);
  }

  lamflow::Status BeginRun(lamflow::Context &cc) override {
    const char *pattern = nullptr;
    if (cc.RequireOption("pattern", &pattern) != LAMFLOW_OK || !pattern ||
        !*pattern) {
      return cc.Fail("ImageSequenceWrite requires options.pattern");
    }
    std::string error;
    if (!lamflow::detail::ParseSequencePattern(pattern, &pattern_, &error))
      return cc.Fail(("ImageSequenceWrite: " + error).c_str());

    next_index_ = cc.OptionI64("start", 0);
    step_ = cc.OptionI64("step", 1);
    if (next_index_ < 0)
      return cc.Fail("ImageSequenceWrite options.start must be non-negative");
    if (step_ <= 0)
      return cc.Fail("ImageSequenceWrite options.step must be positive");
    if (!lamflow::detail::ParseColorOrder(cc.OptionStr("color_order", "rgb"),
                                         &color_order_, &error)) {
      return cc.Fail(error.c_str());
    }
    quality_ = cc.OptionI64("quality", 90);
    if (quality_ < 1 || quality_ > 100)
      return cc.Fail("ImageSequenceWrite options.quality must be in [1, 100]");
    exhausted_ = false;
    return lamflow::Status::Ok();
  }

  lamflow::Status Process(lamflow::Context &cc) override {
    if (exhausted_)
      return cc.Fail("ImageSequenceWrite sequence index overflow");

    lamflow::Packet packet = cc.TakeInput(0);
    LamFlowBuffer buffer{};
    LAMFLOW_RET_CHECK_MSG(cc, packet.AsBuffer(&buffer),
                         "ImageSequenceWrite input must be a BUFFER packet");
    lamflow::detail::ImageShape shape;
    std::vector<uint8_t> pixels;
    std::string error;
    if (!lamflow::detail::ReadImageBuffer(buffer, &shape, &pixels, &error))
      return cc.Fail(("ImageSequenceWrite: " + error).c_str());

    const std::string path =
        lamflow::detail::FormatSequencePath(pattern_, next_index_);
    const std::filesystem::path output_path(path);
    const std::filesystem::path parent = output_path.parent_path();
    if (!parent.empty()) {
      std::error_code ec;
      std::filesystem::create_directories(parent, ec);
      if (ec)
        return cc.Fail(("ImageSequenceWrite: cannot create directory " +
                        parent.string() + ": " + ec.message()).c_str());
    }
    if (!lamflow::detail::WriteImage(path, pixels.data(), shape.width,
                                    shape.height, shape.channels, color_order_,
                                    static_cast<int>(quality_), &error)) {
      return cc.Fail(("ImageSequenceWrite: " + path + ": " + error).c_str());
    }

    cc.CounterAdd("images_written");
    if (next_index_ > std::numeric_limits<int64_t>::max() - step_) {
      // The current index is valid; only another input would overflow.
      exhausted_ = true;
      return lamflow::Status::Ok();
    }
    next_index_ += step_;
    return lamflow::Status::Ok();
  }

 private:
  lamflow::detail::SequencePattern pattern_;
  lamflow::detail::ColorOrder color_order_ = lamflow::detail::ColorOrder::kRgb;
  int64_t next_index_ = 0;
  int64_t step_ = 1;
  bool exhausted_ = false;
  int64_t quality_ = 90;
};
} // namespace

namespace {
lamflow::KernelRegistration<ImageSequenceWriteKernel>
    g_register_ImageSequenceWriteKernel("ImageSequenceWrite");
} // namespace
