#include <cstdint>
#include <fstream>
#include <string>


#ifdef LAMFLOW_KERNEL_PLUGIN
#include "lamflow/plugin.hpp"
#else
#include "lamflow/flow.hpp"
#endif

namespace {
class AudioFileWriteKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSetBuiltin(0, LAMFLOW_TYPE_BYTES);
  }

  lamflow::Status BeginRun(lamflow::Context& cc) override {
    const char* path = nullptr;
    if (cc.RequireOption("path", &path) != LAMFLOW_OK || !path || !*path)
      return cc.Fail("options.path is required for AudioFileWrite");
    path_ = path;
    const bool append = cc.OptionBool("append", false);
    if (output_.is_open()) output_.close();
    output_.clear();
    output_.open(path_, std::ios::binary | (append ? std::ios::app : std::ios::trunc));
    if (!output_)
      return cc.Fail(("AudioFileWrite: cannot open file for writing: " + path_).c_str());
    return lamflow::Status::Ok();
  }

  lamflow::Status Process(lamflow::Context& cc) override {
    lamflow::Packet packet = cc.TakeInput(0);
    const void* data = nullptr;
    size_t size = 0;
    if (!packet.AsBytes(&data, &size))
      return cc.Fail("AudioFileWrite input must be a BYTES packet");
    if (size != 0)
      output_.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    if (!output_) return cc.Fail("AudioFileWrite: failed to write output file");
    cc.CounterAdd("audio.bytes_written", static_cast<int64_t>(size));
    return lamflow::Status::Ok();
  }

  lamflow::Status EndRun(lamflow::Context& cc) override {
    if (!output_.is_open()) return lamflow::Status::Ok();
    output_.flush();
    const bool flushed = static_cast<bool>(output_);
    output_.close();
    const bool closed = static_cast<bool>(output_);
    if (!flushed)
      return cc.Fail("AudioFileWrite: failed to flush output file");
    if (!closed)
      return cc.Fail("AudioFileWrite: failed to close output file");
    return lamflow::Status::Ok();
  }

  lamflow::Status Shutdown(lamflow::Context& cc) override {
    if (!output_.is_open()) return lamflow::Status::Ok();
    output_.close();
    if (!output_) return cc.Fail("AudioFileWrite: failed to close output file");
    return lamflow::Status::Ok();
  }

 private:
  std::string path_;
  std::ofstream output_;
};
}  // namespace

namespace {
lamflow::KernelRegistration<AudioFileWriteKernel> g_register_AudioFileWriteKernel("AudioFileWrite");
}  // namespace
