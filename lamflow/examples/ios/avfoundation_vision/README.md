# LamFlow iOS AVFoundation Real-Time Vision Demo

End-to-end iOS camera vision app demonstrating **zero-copy CoreVideo (`CVPixelBuffer`) frame ingestion**, **bounded backpressure (`lamflow_input_try_send` + `LAMFLOW_POLLER_LATEST`)**, **zero-downtime live option tuning**, and **warm `Graph::reset()` pause/resume** on top of `CLamFlow.xcframework` + SwiftPM (`import LamFlow`).

- **Real iPhone / iPad**: captures live 720p frames from `AVCaptureSession` in either **NV12 Y-plane** (`kCVPixelFormatType_420YpCbCr8BiPlanarFullRange`) or **32BGRA** (`kCVPixelFormatType_32BGRA`), locks the `CVPixelBuffer`, and hands its raw plane pointer + CoreVideo row stride directly to `lamflow_packet_adopt_buffer` with an exact-once unlock/release callback.
- **iOS Simulator**: automatically activates an animated 720p synthetic feed so you can run, drag live sliders, switch resize resolution, and inspect HUD metrics immediately in Simulator without a physical camera.
- **Host CI / Headless Verification**: the portable C++17 `Core/` library + `lamflow_ios_vision_bench` builds and runs on Linux and macOS against an installed LamFlow SDK to verify zero-copy adoption, BGRA→RGBA channel conversion, live option rollback, warm reset, and frame throughput.

## Architecture

```text
AVCaptureSession (720p NV12 or 32BGRA)
  └─ AVCaptureVideoDataOutput (captureQueue)
       └─ CVPixelBufferLockBaseAddress(.readOnly)
            └─ lamflow_packet_adopt_buffer(LAMFLOW_BUF_FLAG_READONLY, strides=[bytesPerRow, ...])
                 ├─ WOULD_BLOCK -> lamflow_packet_drop -> CVPixelBufferUnlockBaseAddress (zero stall)
                 └─ Accepted -> LamFlow ThreadPoolExecutor (2 threads, input_queues: packets=2, overflow=drop_oldest)
                      ├─ preprocess: ResizeKernel (live-resizable 320x240 / 480x360 / 640x480)
                      └─ analyze:    CameraVisionKernel (edges / motion / thermal / luma / color)
                           ├─ metrics_json  (Poller LATEST, cap=1) ─┐
                           └─ overlay_rgba  (Poller LATEST, cap=1) ─┴─> SwiftUI 60 Hz preview + HUD
```

## Quick Start (Xcode / Real iPhone or iOS Simulator)

### Prerequisites

- macOS with Xcode 15+ (iOS 16+ SDK)
- Rust toolchain with Apple targets (`rustup target add aarch64-apple-ios aarch64-apple-ios-sim aarch64-apple-darwin`) and CMake (only needed if building `CLamFlow.xcframework` locally)
- [XcodeGen](https://github.com/yonaskolb/XcodeGen) (`brew install xcodegen`)

### 1. Generate & Build the App

```bash
# Builds CLamFlow.xcframework (if not already present), generates LamFlowVisionDemo.xcodeproj,
# and verifies an unsigned iOS Simulator build:
./lamflow/examples/ios/avfoundation_vision/scripts/build_ios_demo.sh

# Or open directly in Xcode to select your Apple Development Team and run on a physical iPhone:
./lamflow/examples/ios/avfoundation_vision/scripts/build_ios_demo.sh --open
```

If you prefer a prebuilt release binary instead of building `CLamFlow.xcframework` locally, unzip `CLamFlow-<tag>.xcframework.zip` from [GitHub Releases](https://github.com/lamflow/lamflow/releases) into `lamflow/apple/CLamFlow.xcframework` and pass `--skip-xcframework`.

### 2. Run on a Physical iPhone / iPad

1. Open `LamFlowVisionDemo.xcodeproj` in Xcode (`--open`).
2. Select the **LamFlowVisionDemo** target → **Signing & Capabilities** → pick your **Team**.
3. Connect an iPhone/iPad (iOS 16+) and press **⌘R**.
4. Grant camera permission when prompted. Try:
   - Switching modes (**Edges / Motion / Thermal / Luma / Color**) — updates live via `lamflow_graph_update_node_options` without restarting the graph (`OPT v` increments in the HUD).
   - Dragging **Edge Threshold** and **Contrast** sliders smoothly at 30–60 FPS.
   - Switching resolution (**320×240 / 480×360 / 640×480**) live on `ResizeKernel`.
   - Switching **NV12 Y-Plane** vs **32BGRA** zero-copy CoreVideo capture, flipping front/back cameras, and pausing/resuming via warm `Graph::reset()`.

## Host Verification & Synthetic Benchmark (Linux / macOS)

```bash
# Assuming LamFlow SDK is installed at <sdk-prefix>:
cmake -S lamflow/examples/ios/avfoundation_vision/Core \
      -B build-ios-vision-bench \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_PREFIX_PATH=<sdk-prefix>
cmake --build build-ios-vision-bench --parallel
./build-ios-vision-bench/lamflow_ios_vision_bench \
  lamflow/examples/ios/avfoundation_vision/Resources/vision_pipeline.yaml 120
```

## Zero-Copy Swift API Note

In addition to the C++ `Core/` bridge used by this app's custom `CameraVisionKernel`, the Swift package `LamFlow` (`lamflow/apple`) also exposes `Packet(adoptingBuffer:dtype:shape:strides:readOnly:timestamp:onRelease:)` for adopting locked `CVPixelBuffer` planes directly from pure Swift graphs without writing C++ glue.
