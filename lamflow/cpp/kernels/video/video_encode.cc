#include <memory>
#include <string>
#include <vector>

#include "ffmpeg/video_ffmpeg.hpp"

namespace {
class VideoEncodeKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSetBuiltin(0, LAMFLOW_TYPE_BUFFER);
    c.OutputSetBuiltin(0, LAMFLOW_TYPE_BYTES);
  }

  lamflow::Status BeginRun(lamflow::Context& cc) override {
    encoder_.reset();
    const char* format = nullptr;
    if (cc.RequireOption("format", &format) != LAMFLOW_OK || !format || !*format)
      return cc.Fail("VideoEncode requires option format");
    const std::string selected(format);
    if (selected == "h264") {
      encoder_ = std::make_unique<lamflow::ffmpeg::VideoEncoder>(AV_CODEC_ID_H264, "mp4");
    } else if (selected == "h265") {
      encoder_ = std::make_unique<lamflow::ffmpeg::VideoEncoder>(AV_CODEC_ID_H265, "mp4");
    } else {
      return cc.Fail(
          ("VideoEncode option format must be h264 or h265, got " + selected)
              .c_str());
    }
    return lamflow::Status::Ok();
  }

  lamflow::Status Process(lamflow::Context& cc) override {
    lamflow::Packet input = cc.TakeInput(0);
    lamflow::ffmpeg::VideoFrame frame;
    std::string error;
    if (!lamflow::ffmpeg::ExtractVideoPacket(input, &frame, &error))
      return cc.Fail(("VideoEncode: " + error).c_str());
    if (!encoder_->AddFrame(frame, &error))
      return cc.Fail(("VideoEncode: " + error).c_str());
    cc.CounterAdd("video.frames_encoded", 1);
    return lamflow::Status::Ok();
  }

  lamflow::Status EndRun(lamflow::Context& cc) override {
    if (cc.TerminationKind() != LAMFLOW_TERMINATION_KIND_NORMAL || !encoder_)
      return lamflow::Status::Ok();
    std::vector<uint8_t> bytes;
    std::string error;
    if (!encoder_->Finish(&bytes, &error))
      return cc.Fail(("VideoEncode: " + error).c_str());
    lamflow::Packet packet =
        lamflow::ffmpeg::MakeBytesPacket(bytes).At(LAMFLOW_TS_POST_STREAM);
    if (packet.IsEmpty()) return cc.Fail("VideoEncode: failed to allocate output packet");
    cc.Emit(0, std::move(packet));
    cc.CounterAdd("video.bytes_encoded", static_cast<int64_t>(bytes.size()));
    return lamflow::Status::Ok();
  }

 private:
  std::unique_ptr<lamflow::ffmpeg::VideoEncoder> encoder_;
};
}  // namespace

namespace {
lamflow::KernelRegistration<VideoEncodeKernel> g_register_VideoEncodeKernel("VideoEncode");
}  // namespace
