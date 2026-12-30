# LamFlow Web SDK — Browser Demo

Interactive browser example built on top of `@lamflow/web` (`lamflow/web/`), showcasing:

- **Zero built-in Rust business kernels**: all image kernels (`DemoRgbaToGray`, `DemoSobelEdge`, `DemoThreshold`, `DemoInvertInPlace`) are written in plain JS in `kernels.mjs` and registered dynamically via `registerKernel()`.
- **Main Thread vs. Dedicated Web Worker**: toggle between zero-copy WASM linear memory on the main thread and off-main-thread execution with `Transferable ArrayBuffer` messaging.
- **Synthetic Scene or Live Webcam (`getUserMedia`)**: test instantly without a camera, or switch to live webcam capture via `CameraStream`.
- **Live YAML Editing & Observability**: switch presets or edit the LamFlow YAML graph live, inspect node stats and GraphViz DOT, and download Chrome Trace JSON for `chrome://tracing` or Perfetto.

## Quick Start

1. Build the WebAssembly package once:

```bash
cd lamflow/web
./scripts/build.sh
```

2. Serve the repository root over HTTP (required for ES modules, WASM, and Web Workers):

```bash
cd /path/to/lamflow
python3 -m http.server 8080
```

3. Open in your browser:

```text
http://localhost:8080/lamflow/examples/web/browser_demo/
```
