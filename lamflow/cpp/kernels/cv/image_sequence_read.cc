#include <cstdint>
#include <cstring>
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
class ImageSequenceReadKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract &c) {
    c.OutputSetBuiltin(0, LAMFLOW_TYPE_BUFFER);
  }

  lamflow::Status BeginRun(lamflow::Context &cc) override {
    const char *pattern = nullptr;
    if (cc.RequireOption("pattern", &pattern) != LAMFLOW_OK || !pattern ||
        !*pattern) {
      return cc.Fail("ImageSequenceRead requires options.pattern");
    }
    std::string error;
    if (!lamflow::detail::ParseSequencePattern(pattern, &pattern_, &error))
      return cc.Fail(("ImageSequenceRead: " + error).c_str());

    start_ = cc.OptionI64("start", 0);
    step_ = cc.OptionI64("step", 1);
    count_ = cc.OptionI64("count", 0);
    if (start_ < 0)
      return cc.Fail("ImageSequenceRead options.start must be non-negative");
    if (step_ <= 0)
      return cc.Fail("ImageSequenceRead options.step must be positive");
    if (count_ < 0)
      return cc.Fail("ImageSequenceRead options.count must be non-negative");
    if (!lamflow::detail::ParseColorOrder(cc.OptionStr("color_order", "rgb"),
                                         &color_order_, &error)) {
      return cc.Fail(error.c_str());
    }
    next_index_ = start_;
    frames_read_ = 0;
    done_ = false;
    return lamflow::Status::Ok();
  }

  lamflow::Status Process(lamflow::Context &cc) override {
    if (done_) {
      cc.SourceDone();
      return lamflow::Status::Ok();
    }

    const std::string path =
        lamflow::detail::FormatSequencePath(pattern_, next_index_);
    std::error_code ec;
    const bool exists = std::filesystem::exists(path, ec);
    if (ec)
      return cc.Fail(("ImageSequenceRead: cannot inspect " + path + ": " +
                      ec.message()).c_str());
    if (!exists) {
      if (count_ == 0 && frames_read_ > 0) {
        done_ = true;
        cc.SourceDone();
        return lamflow::Status::Ok();
      }
      if (count_ == 0)
        return cc.Fail(("ImageSequenceRead: no images found matching " + path)
                           .c_str());
      return cc.Fail(("ImageSequenceRead: missing image " + path).c_str());
    }

    lamflow::detail::DecodedImage image;
    std::string error;
    if (!lamflow::detail::ReadImage(path, color_order_, &image, &error))
      return cc.Fail(("ImageSequenceRead: " + path + ": " + error).c_str());

    lamflow::detail::ImageShape shape{image.width, image.height, image.channels};
    LamFlowBuffer output{};
    lamflow::Packet packet = lamflow::detail::NewImagePacket(shape, &output);
    if (packet.IsEmpty()) return cc.Fail(lamflow_last_error());
    std::memcpy(output.data, image.pixels.data(), image.pixels.size());
    cc.CounterAdd("images_read");
    cc.Emit(0, std::move(packet));
    ++frames_read_;

    if (count_ > 0 && frames_read_ >= count_) {
      done_ = true;
      cc.SourceDone();
      return lamflow::Status::Ok();
    }
    if (next_index_ > std::numeric_limits<int64_t>::max() - step_) {
      if (count_ > 0)
        return cc.Fail("ImageSequenceRead: sequence index overflow before "
                       "requested count");
      done_ = true;
      cc.SourceDone();
      return lamflow::Status::Ok();
    }
    next_index_ += step_;
    return lamflow::Status::Ok();
  }

 private:
  lamflow::detail::SequencePattern pattern_;
  lamflow::detail::ColorOrder color_order_ = lamflow::detail::ColorOrder::kRgb;
  int64_t start_ = 0;
  int64_t step_ = 1;
  int64_t count_ = 0;
  int64_t next_index_ = 0;
  int64_t frames_read_ = 0;
  bool done_ = false;
};
} // namespace

namespace {
lamflow::KernelRegistration<ImageSequenceReadKernel>
    g_register_ImageSequenceReadKernel("ImageSequenceRead");
} // namespace
