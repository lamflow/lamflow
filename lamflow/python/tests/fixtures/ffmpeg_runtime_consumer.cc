extern "C" void* av_frame_alloc();

// Loaded with lazy binding before LamFlow loads FFmpeg. Its first call happens
// afterwards, so it detects whether LamFlow changed the process-wide symbol that
// an already-present consumer resolves.
extern "C" int lamflow_test_consume_av_frame_alloc() {
  return av_frame_alloc() == nullptr ? 1 : 0;
}
