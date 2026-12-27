#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>

#include "ffmpeg/video_ffmpeg.hpp"

namespace {
class VideoCaptureKernel : public lmflow::Kernel {
 public:
  static void GetContract(lmflow::Contract& c) {
    c.OutputSetBuiltin(0, LMFLOW_TYPE_BUFFER);
  }

  lmflow::Status BeginRun(lmflow::Context& cc) override {
    captured_frames_ = 0;
    done_ = false;
    reconnects_used_ = 0;
    has_emitted_ts_ = false;
    last_emitted_ts_ = 0;
    reconnect_ts_offset_ = 0;
    needs_reconnect_offset_ = false;
    last_nominal_step_us_ = 33333;
    input_format_ = cc.OptionStr("input_format", lmflow::ffmpeg::DefaultVideoInputFormat());
    const char* path = nullptr;
    if (cc.RequireOption("path", &path) != LMFLOW_OK || !path || !*path)
      return cc.Fail("options.path is required for VideoCapture");
    path_ = path;
    duration_ms_ = cc.OptionI64("duration_ms", 0);
    max_frames_ = cc.OptionI64("max_frames", 0);
    max_reconnects_ = cc.OptionI64("max_reconnects", 0);
    reconnect_delay_ms_ = cc.OptionI64("reconnect_delay_ms", 100);
    if (duration_ms_ < 0 || max_frames_ < 0 || max_reconnects_ < 0 ||
        reconnect_delay_ms_ < 0)
      return cc.Fail("VideoCapture options must be non-negative");
    std::string error;
    if (!decoder_.OpenDevice(input_format_.c_str(), path_.c_str(), &error))
      return cc.Fail(("VideoCapture: " + error).c_str());
    started_at_ = std::chrono::steady_clock::now();
    return lmflow::Status::Ok();
  }

  lmflow::Status Process(lmflow::Context& cc) override {
    if (done_) {
      cc.SourceDone();
      return lmflow::Status::Ok();
    }
    if ((max_frames_ > 0 && captured_frames_ >= max_frames_) ||
        DurationReached()) {
      done_ = true;
      cc.SourceDone();
      return lmflow::Status::Ok();
    }
    lmflow::ffmpeg::VideoFrame frame;
    bool eof = false;
    std::string error;
    while (!decoder_.NextFrame(&frame, &eof, &error)) {
      if (!TryReconnect(cc, &error))
        return cc.Fail(("VideoCapture: " + error).c_str());
    }
    if (eof) {
      done_ = true;
      cc.SourceDone();
      return lmflow::Status::Ok();
    }
    AdjustTimestamp(&frame);
    lmflow::Packet packet = lmflow::ffmpeg::MakeVideoPacket(frame);
    if (packet.IsEmpty()) return cc.Fail("VideoCapture: failed to allocate output buffer");
    cc.Emit(0, std::move(packet));
    cc.CounterAdd("video.frames", 1);
    ++captured_frames_;
    if ((max_frames_ > 0 && captured_frames_ >= max_frames_) ||
        DurationReached()) {
      done_ = true;
    }
    return lmflow::Status::Ok();
  }

  lmflow::Status EndRun(lmflow::Context&) override {
    decoder_.Close();
    return lmflow::Status::Ok();
  }

  lmflow::Status Shutdown(lmflow::Context&) override {
    decoder_.Close();
    return lmflow::Status::Ok();
  }

 private:
  bool TryReconnect(lmflow::Context& cc, std::string* error) {
    while (reconnects_used_ < max_reconnects_) {
      decoder_.Close();
      if (reconnect_delay_ms_ > 0) {
        std::this_thread::sleep_for(
            std::chrono::milliseconds(reconnect_delay_ms_));
      }
      ++reconnects_used_;
      cc.CounterAdd("video.reconnects", 1);
      std::string reopen_error;
      if (decoder_.OpenDevice(input_format_.c_str(), path_.c_str(),
                              &reopen_error)) {
        needs_reconnect_offset_ = has_emitted_ts_;
        return true;
      }
      if (error) *error = reopen_error;
    }
    return false;
  }

  void AdjustTimestamp(lmflow::ffmpeg::VideoFrame* frame) {
    const int64_t step = lmflow::ffmpeg::NominalVideoFrameDurationUs(
        frame->fps_num, frame->fps_den);
    if (step > 0) last_nominal_step_us_ = step;

    int64_t ts = frame->timestamp_us < 0 ? 0 : frame->timestamp_us;
    if (needs_reconnect_offset_) {
      const int64_t min_next =
          last_emitted_ts_ >= LMFLOW_TS_MAX - last_nominal_step_us_
              ? LMFLOW_TS_MAX
              : last_emitted_ts_ + last_nominal_step_us_;
      reconnect_ts_offset_ = ts < min_next ? (min_next - ts) : 0;
      needs_reconnect_offset_ = false;
    }
    if (reconnect_ts_offset_ > 0) {
      ts = ts > LMFLOW_TS_MAX - reconnect_ts_offset_
               ? LMFLOW_TS_MAX
               : ts + reconnect_ts_offset_;
    }
    if (has_emitted_ts_ && ts <= last_emitted_ts_) {
      ts = last_emitted_ts_ < LMFLOW_TS_MAX ? last_emitted_ts_ + 1
                                            : LMFLOW_TS_MAX;
    }
    frame->timestamp_us = ts;
    last_emitted_ts_ = ts;
    has_emitted_ts_ = true;
  }

  bool DurationReached() const {
    if (duration_ms_ <= 0) return false;
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started_at_);
    return elapsed.count() >= duration_ms_;
  }

  lmflow::ffmpeg::VideoDecoder decoder_;
  std::string input_format_;
  std::string path_;
  int64_t duration_ms_ = 0;
  int64_t max_frames_ = 0;
  int64_t max_reconnects_ = 0;
  int64_t reconnect_delay_ms_ = 100;
  int64_t reconnects_used_ = 0;
  int64_t captured_frames_ = 0;
  bool has_emitted_ts_ = false;
  int64_t last_emitted_ts_ = 0;
  int64_t reconnect_ts_offset_ = 0;
  bool needs_reconnect_offset_ = false;
  int64_t last_nominal_step_us_ = 33333;
  std::chrono::steady_clock::time_point started_at_{};
  bool done_ = false;
};
}  // namespace

namespace {
lmflow::KernelRegistration<VideoCaptureKernel> g_register_VideoCaptureKernel("VideoCapture");
}  // namespace
