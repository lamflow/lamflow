#include <lamflow/plugin.hpp>

#include "audio_capture_source.hpp"
#include "audio_playback_sink.hpp"
#include "mjpeg_http_sink.hpp"
#include "synthetic_video_source.hpp"

using AudioPlaybackSinkKernel = lamflow_rt::AudioPlaybackSinkKernel;
using AudioCaptureSourceKernel = lamflow_rt::AudioCaptureSourceKernel;
using MjpegHttpSinkKernel = lamflow_rt::MjpegHttpSinkKernel;
using SyntheticVideoSourceKernel = lamflow_rt::SyntheticVideoSourceKernel;

LAMFLOW_REGISTER_KERNEL_AS(AudioPlaybackSinkKernel, "AudioPlaybackSink");
LAMFLOW_REGISTER_KERNEL_AS(AudioCaptureSourceKernel, "AudioCaptureSource");
LAMFLOW_REGISTER_KERNEL_AS(MjpegHttpSinkKernel, "MjpegHttpSink");
LAMFLOW_REGISTER_KERNEL_AS(SyntheticVideoSourceKernel, "SyntheticVideoSource");

LAMFLOW_DEFINE_KERNEL_PLUGIN()
