#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "image_buffer.hpp"
#include "image_geometry.hpp"
#include "../kernel_api.hpp"

namespace {
class ResizeKernel : public lamflow::Kernel {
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
                         "ResizeKernel input must be a BUFFER packet");
    lamflow::detail::ImageShape shape;
    std::vector<uint8_t> pixels;
    std::string error;
    if (!lamflow::detail::ReadImageBuffer(buffer, &shape, &pixels, &error)) {
      return cc.Fail(("ResizeKernel: " + error).c_str());
    }
    std::vector<uint8_t> resized;
    if (!lamflow::detail::ResizeImage(pixels.data(), shape.width, shape.height,
                                     shape.channels, static_cast<int>(width_),
                                     static_cast<int>(height_), &resized,
                                     &error)) {
      return cc.Fail(("ResizeKernel: " + error).c_str());
    }
    lamflow::detail::ImageShape output_shape{
        static_cast<int>(width_), static_cast<int>(height_), shape.channels};
    LamFlowBuffer output{};
    lamflow::Packet result =
        lamflow::detail::NewImagePacket(output_shape, &output);
    if (result.IsEmpty())
      return cc.Fail(lamflow_last_error());
    std::memcpy(output.data, resized.data(), resized.size());
    cc.CounterAdd("images_resized");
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
    if (next_width <= 0 || next_height <= 0)
      return cc.Fail("resize width and height must be positive");
    if (next_width > std::numeric_limits<int>::max() ||
        next_height > std::numeric_limits<int>::max()) {
      return cc.Fail(
          "resize width and height exceed the supported integer range");
    }
    const char *interpolation = nullptr;
    if (cc.HasOption("interpolation")) {
      LAMFLOW_RET_CHECK_MSG(
          cc, cc.RequireOption("interpolation", &interpolation) == LAMFLOW_OK,
          "options.interpolation must be a string");
      if (std::string(interpolation) != "nearest") {
        return cc.Fail("options.interpolation must be 'nearest'");
      }
    }
    width_ = next_width;
    height_ = next_height;
    return lamflow::Status::Ok();
  }

  int64_t width_ = 0;
  int64_t height_ = 0;
};
} // namespace

namespace {
lamflow::KernelRegistration<ResizeKernel> g_register_ResizeKernel("ResizeKernel");
}  // namespace
