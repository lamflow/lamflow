#include <memory>
#include <string>
#include <vector>

#include "ffmpeg/audio_ffmpeg.hpp"

namespace {
class AudioEncodeKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSetBuiltin(0, LAMFLOW_TYPE_BUFFER);
    c.OutputSetBuiltin(0, LAMFLOW_TYPE_BYTES);
  }

  lamflow::Status BeginRun(lamflow::Context& cc) override {
    encoder_.reset();
    has_frames_ = false;
    const char* format = nullptr;
    if (cc.RequireOption("format", &format) != LAMFLOW_OK || !format || !*format)
      return cc.Fail("AudioEncode requires option format");
    const std::string selected(format);
    if (selected == "mp3") {
      encoder_ = std::make_unique<lamflow::ffmpeg::AudioEncoder>(AV_CODEC_ID_MP3, "mp3");
    } else if (selected == "wav") {
      encoder_ = std::make_unique<lamflow::ffmpeg::AudioEncoder>(
          AV_CODEC_ID_PCM_S16LE, "wav");
    } else if (selected == "aac") {
      encoder_ = std::make_unique<lamflow::ffmpeg::AudioEncoder>(AV_CODEC_ID_AAC, "mp4");
    } else {
      return cc.Fail(
          ("AudioEncode option format must be mp3, wav, or aac, got " + selected)
              .c_str());
    }
    return lamflow::Status::Ok();
  }

  lamflow::Status Process(lamflow::Context& cc) override {
    lamflow::Packet input = cc.TakeInput(0);
    lamflow::ffmpeg::AudioFrame frame;
    std::string error;
    if (!lamflow::ffmpeg::ExtractAudioPacket(input, &frame, &error))
      return cc.Fail(("AudioEncode: " + error).c_str());
    if (!encoder_->AddFrame(frame, &error))
      return cc.Fail(("AudioEncode: " + error).c_str());
    has_frames_ = true;
    cc.CounterAdd("audio.frames_encoded",
                  static_cast<int64_t>(frame.samples.size() / frame.channels));
    return lamflow::Status::Ok();
  }

  lamflow::Status EndRun(lamflow::Context& cc) override {
    if (cc.TerminationKind() != LAMFLOW_TERMINATION_KIND_NORMAL || !has_frames_ || !encoder_)
      return lamflow::Status::Ok();
    std::vector<uint8_t> bytes;
    std::string error;
    if (!encoder_->Finish(&bytes, &error))
      return cc.Fail(("AudioEncode: " + error).c_str());
    lamflow::Packet packet =
        lamflow::ffmpeg::MakeBytesPacket(bytes).At(LAMFLOW_TS_POST_STREAM);
    if (packet.IsEmpty()) return cc.Fail("AudioEncode: failed to allocate output packet");
    cc.Emit(0, std::move(packet));
    cc.CounterAdd("audio.bytes_encoded", static_cast<int64_t>(bytes.size()));
    return lamflow::Status::Ok();
  }

 private:
  std::unique_ptr<lamflow::ffmpeg::AudioEncoder> encoder_;
  bool has_frames_ = false;
};
}  // namespace

namespace {
lamflow::KernelRegistration<AudioEncodeKernel> g_register_AudioEncodeKernel("AudioEncode");
}  // namespace
