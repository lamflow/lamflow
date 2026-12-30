#include <string>
#include <vector>

#include "ffmpeg/ffmpeg_common.hpp"

namespace {
class AudioFileReadKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.OutputSetBuiltin(0, LAMFLOW_TYPE_BYTES);
  }

  lamflow::Status BeginRun(lamflow::Context& cc) override {
    const char* path = nullptr;
    if (cc.RequireOption("path", &path) != LAMFLOW_OK || !path || !*path)
      return cc.Fail("options.path is required for AudioFileRead");
    path_ = path;
    emitted_ = false;
    return lamflow::Status::Ok();
  }

  lamflow::Status Process(lamflow::Context& cc) override {
    if (emitted_) {
      cc.SourceDone();
      return lamflow::Status::Ok();
    }
    std::vector<uint8_t> bytes;
    std::string error;
    if (!lamflow::ffmpeg::ReadFile(path_, &bytes, &error))
      return cc.Fail(("AudioFileRead: " + error).c_str());
    lamflow::Packet packet = lamflow::ffmpeg::MakeBytesPacket(bytes);
    if (packet.IsEmpty()) return cc.Fail("AudioFileRead: failed to allocate output packet");
    cc.Emit(0, std::move(packet));
    cc.CounterAdd("audio.bytes_read", static_cast<int64_t>(bytes.size()));
    emitted_ = true;
    return lamflow::Status::Ok();
  }

 private:
  std::string path_;
  bool emitted_ = false;
};
}  // namespace

namespace {
lamflow::KernelRegistration<AudioFileReadKernel> g_register_AudioFileReadKernel("AudioFileRead");
}  // namespace
