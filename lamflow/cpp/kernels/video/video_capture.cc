#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>

#include "ffmpeg/video_ffmpeg.hpp"

namespace {
class VideoCaptureKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.OutputSetBuiltin(0, LAMFLOW_TYPE_BUFFER);
  }

  lamflow::Status BeginRun(lamflow::Context& cc) override {
    captured_frames_ = 0;
    done_ = false;
    reconnects_used_ = 0;
    has_emitted_ts_ = false;
    last_emitted_ts_ = 0;
    reconnect_ts_offset_ = 0;
    needs_reconnect_offset_ = false;
    last_nominal_step_us_ = 33333;
    input_format_ = cc.OptionStr("input_format", lamflow::ffmpeg::DefaultVideoInputFormat());
    const char* path = nullptr;
    if (cc.RequireOption("path", &path) != LAMFLOW_OK || !path || !*path)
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
    return lamflow::Status::Ok();
  }

  lamflow::Status Process(lamflow::Context& cc) override {
    if (done_) {
      cc.SourceDone();
      return lamflow::Status::Ok();
    }
    if ((max_frames_ > 0 && captured_frames_ >= max_frames_) ||
        DurationReached()) {
      done_ = true;
      cc.SourceDone();
      return lamflow::Status::Ok();
    }
    lamflow::ffmpeg::VideoFrame frame;
    bool eof = false;
    std::string error;
    while (!decoder_.NextFrame(&frame, &eof, &error)) {
      if (!TryReconnect(cc, &error))
        return cc.Fail(("VideoCapture: " + error).c_str());
    }
    if (eof) {
      done_ = true;
      cc.SourceDone();
      return lamflow::Status::Ok();
    }
    AdjustTimestamp(&frame);
    lamflow::Packet packet = lamflow::ffmpeg::MakeVideoPacket(frame);
    if (packet.IsEmpty()) return cc.Fail("VideoCapture: failed to allocate output buffer");
    cc.Emit(0, std::move(packet));
    cc.CounterAdd("video.frames", 1);
    ++captured_frames_;
    if ((max_frames_ > 0 && captured_frames_ >= max_frames_) ||
        DurationReached()) {
      done_ = true;
    }
    return lamflow::Status::Ok();
  }

  lamflow::Status EndRun(lamflow::Context&) override {
    decoder_.Close();
    return lamflow::Status::Ok();
  }

  lamflow::Status Shutdown(lamflow::Context&) override {
    decoder_.Close();
    return lamflow::Status::Ok();
  }

 private:
  bool TryReconnect(lamflow::Context& cc, std::string* error) {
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

  void AdjustTimestamp(lamflow::ffmpeg::VideoFrame* frame) {
    const int64_t step = lamflow::ffmpeg::NominalVideoFrameDurationUs(
        frame->fps_num, frame->fps_den);
    if (step > 0) last_nominal_step_us_ = step;

    int64_t ts = frame->timestamp_us < 0 ? 0 : frame->timestamp_us;
    if (needs_reconnect_offset_) {
      const int64_t min_next =
          last_emitted_ts_ >= LAMFLOW_TS_MAX - last_nominal_step_us_
              ? LAMFLOW_TS_MAX
              : last_emitted_ts_ + last_nominal_step_us_;
      reconnect_ts_offset_ = ts < min_next ? (min_next - ts) : 0;
      needs_reconnect_offset_ = false;
    }
    if (reconnect_ts_offset_ > 0) {
      ts = ts > LAMFLOW_TS_MAX - reconnect_ts_offset_
               ? LAMFLOW_TS_MAX
               : ts + reconnect_ts_offset_;
    }
    if (has_emitted_ts_ && ts <= last_emitted_ts_) {
      ts = last_emitted_ts_ < LAMFLOW_TS_MAX ? last_emitted_ts_ + 1
                                            : LAMFLOW_TS_MAX;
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

  lamflow::ffmpeg::VideoDecoder decoder_;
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
lamflow::KernelRegistration<VideoCaptureKernel> g_register_VideoCaptureKernel("VideoCapture");
}  // namespace
