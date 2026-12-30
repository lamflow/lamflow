#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>
#include <string>
#include <thread>

#include "ffmpeg/audio_ffmpeg.hpp"

namespace {
class AudioCaptureKernel : public lamflow::Kernel {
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
    last_chunk_duration_us_ = 20000;
    input_format_ = cc.OptionStr("input_format", lamflow::ffmpeg::DefaultAudioInputFormat());
    const char* path = nullptr;
    if (cc.RequireOption("path", &path) != LAMFLOW_OK || !path || !*path)
      return cc.Fail("options.path is required for AudioCapture");
    path_ = path;
    std::string option_error;
    if (!lamflow::ffmpeg::ReadOptionalIntOption(cc, "sample_rate", &sample_rate_,
                                               &option_error) ||
        !lamflow::ffmpeg::ReadOptionalIntOption(cc, "channels", &channels_,
                                               &option_error)) {
      return cc.Fail(option_error.c_str());
    }
    duration_ms_ = cc.OptionI64("duration_ms", 0);
    max_frames_ = cc.OptionI64("max_frames", 0);
    max_reconnects_ = cc.OptionI64("max_reconnects", 0);
    reconnect_delay_ms_ = cc.OptionI64("reconnect_delay_ms", 100);
    if (sample_rate_ < 0 || channels_ < 0 || duration_ms_ < 0 ||
        max_frames_ < 0 || max_reconnects_ < 0 || reconnect_delay_ms_ < 0)
      return cc.Fail("AudioCapture options must be non-negative");
    std::string error;
    if (!decoder_.OpenDevice(input_format_.c_str(), path_.c_str(), sample_rate_,
                             channels_, &error)) {
      return cc.Fail(("AudioCapture: " + error).c_str());
    }
    return lamflow::Status::Ok();
  }

  lamflow::Status Process(lamflow::Context& cc) override {
    if (done_) {
      cc.SourceDone();
      return lamflow::Status::Ok();
    }
    lamflow::ffmpeg::AudioFrame frame;
    bool eof = false;
    std::string error;
    while (!lamflow::ffmpeg::NextNonEmptyAudioFrame(&decoder_, &frame, &eof,
                                                   &error)) {
      if (!TryReconnect(cc, &error))
        return cc.Fail(("AudioCapture: " + error).c_str());
    }
    if (eof) {
      done_ = true;
      cc.SourceDone();
      return lamflow::Status::Ok();
    }

    int64_t frames = static_cast<int64_t>(frame.samples.size() / frame.channels);
    if (max_frames_ > 0)
      frames = std::min(frames, max_frames_ - captured_frames_);
    if (duration_ms_ > 0) {
      const int64_t limit = DurationLimitFrames(frame.sample_rate);
      frames = std::min(frames, limit - captured_frames_);
    }
    if (frames <= 0) {
      done_ = true;
      cc.SourceDone();
      return lamflow::Status::Ok();
    }
    if (frames < static_cast<int64_t>(frame.samples.size() / frame.channels))
      frame.samples.resize(static_cast<size_t>(frames * frame.channels));
    AdjustTimestamp(&frame, frames);
    lamflow::Packet packet = lamflow::ffmpeg::MakeAudioPacket(frame);
    if (packet.IsEmpty()) return cc.Fail("AudioCapture: failed to allocate output buffer");
    cc.Emit(0, std::move(packet));
    cc.CounterAdd("audio.frames", frames);
    captured_frames_ += frames;
    if ((max_frames_ > 0 && captured_frames_ >= max_frames_) ||
        (duration_ms_ > 0 &&
         captured_frames_ >= DurationLimitFrames(frame.sample_rate))) {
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
      cc.CounterAdd("audio.reconnects", 1);
      std::string reopen_error;
      if (decoder_.OpenDevice(input_format_.c_str(), path_.c_str(),
                              sample_rate_, channels_, &reopen_error)) {
        needs_reconnect_offset_ = has_emitted_ts_;
        return true;
      }
      if (error) *error = reopen_error;
    }
    return false;
  }

  void AdjustTimestamp(lamflow::ffmpeg::AudioFrame* frame, int64_t frames) {
    int64_t ts = frame->timestamp_us < 0 ? 0 : frame->timestamp_us;
    if (needs_reconnect_offset_) {
      const int64_t step = std::max<int64_t>(1, last_chunk_duration_us_);
      const int64_t min_next =
          last_emitted_ts_ >= LAMFLOW_TS_MAX - step
              ? LAMFLOW_TS_MAX
              : last_emitted_ts_ + step;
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
    if (frame->sample_rate > 0 && frames > 0) {
      const int64_t dur = av_rescale_q(frames, AVRational{1, frame->sample_rate},
                                       AVRational{1, 1000000});
      if (dur > 0) last_chunk_duration_us_ = dur;
    }
  }

  int64_t DurationLimitFrames(int sample_rate) const {
    if (duration_ms_ <= 0 || sample_rate <= 0) return 0;
    const int64_t limit = av_rescale_q_rnd(
        duration_ms_, AVRational{1, 1000}, AVRational{1, sample_rate}, AV_ROUND_UP);
    return limit < 0 ? std::numeric_limits<int64_t>::max() : limit;
  }

  lamflow::ffmpeg::AudioDecoder decoder_;
  std::string input_format_;
  std::string path_;
  int sample_rate_ = 0;
  int channels_ = 0;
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
  int64_t last_chunk_duration_us_ = 20000;
  bool done_ = false;
};
}  // namespace

namespace {
lamflow::KernelRegistration<AudioCaptureKernel> g_register_AudioCaptureKernel("AudioCapture");
}  // namespace
