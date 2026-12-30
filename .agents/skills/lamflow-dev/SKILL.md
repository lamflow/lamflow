---
name: lamflow-dev
description: Author, unit-test, and package custom LamFlow kernels and out-of-tree plugins in Rust, C++, or Python. Use when implementing the Rust Kernel trait, C++ lamflow::Kernel or plugin.hpp shared libraries, Python @lamflow.kernel classes, declaring port contracts or custom packet types, writing KernelRunner tests, or verifying Core ABI v6 and Plugin ABI v3 compatibility.
---

# LamFlow kernel and plugin authoring

Use this skill when building **custom kernels** or **out-of-tree native
plugins** for LamFlow. For editing, validating, running, or profiling graph YAML
with existing kernels via the CLI, use the `lamflow` skill instead.

## Choosing the implementation target

| Target | Reach for when | Execution & packaging notes |
|---|---|---|
| **Python (`@lamflow.kernel`)** | Rapid prototyping, NumPy/AI glue, host-driven Python graphs | Runs under the GIL; assign Python nodes to `DelegatingExecutor` to avoid GIL contention with C++ pool threads. Exchanges built-in types and zero-copy NumPy buffers across the C++ boundary. |
| **Rust (`lamflow::Kernel`)** | Embedded safe kernels in a Rust host binary/crate | `Kernel: Default + 'static`; graph registration requires `Send` and runs serialized (`max_in_flight: 1`). |
| **C++ plugin (`lamflow/plugin.hpp`)** | Production native throughput, custom C++ packet structs, `max_in_flight > 1`, drop-in CLI/Python extension | Shared library (`.so`/`.dylib`/`.dll`) built via `lamflow_add_plugin()` / `lamflow::plugin`, loaded from `kernels/` / `LAMFLOW_KERNEL_PATH` (CLI) or `lamflow.load_plugin(path)` (Python); zero rebuild of LamFlow required. |

## Standard authoring workflow

1. **Declare the port contract first.**
   Specify input/output payload types (built-ins `I64`, `F64`, `Bool`, `Str`,
   `Bytes`, `Buffer`, registered custom types via `LAMFLOW_DECLARE_TYPE_NAME`,
   or explicit `any`), any tagged ports (`TAG:index`), and
   `required_side_packets`. Keep `get_contract` / `GetContract` pure and fast:
   it runs statically without a kernel instance.
2. **Implement the lifecycle callbacks cleanly.**
   - `initialize` / `Initialize`: once per node instance — parse node `options`,
     validate config, allocate long-lived resources.
   - `begin_run` / `BeginRun`: once per run — reset per-run accumulators.
   - `process` / `Process`: per activation — read inputs, emit outputs or
     advance timestamp bounds; use cooperative source yield instead of spinning.
   - `end_run` / `EndRun`: once per terminated run — emit final summaries or
     encoded blobs **only** when termination is `NORMAL`, always supplying an
     explicit in-stream timestamp (e.g. `PostStream`) because the activation
     timestamp in `EndRun` is `Done`.
   - `shutdown` / `Shutdown`: once at final teardown (also called if
     `Initialize` was attempted and failed) — release initialized resources
     idempotently.
3. **Unit-test in isolation with `KernelRunner`.**
   Drive the kernel directly without a YAML graph through the full lifecycle:
   `initialize -> begin_run -> add_input/process -> try_output/try_next -> end_run -> shutdown`.
   Cover at minimum:
   - happy-path payload & timestamp propagation,
   - repeated runs (`end_run` -> `begin_run`) resetting per-run state,
   - `ERROR` / `CANCELLED` `end_run` omitting normal-only final outputs,
   - missing `required_side_packets` and wrong input payload types rejected.
4. **Verify static contract introspection.**
   - Rust hosts: call `lamflow::probe_kernel_contract("<Name>")` and assert
     `status` (`Declared` or expected `Dynamic`), ports, types, and
     `required_side_packets`.
   - CLI plugins: place the built module in a test directory and run
     `LAMFLOW_KERNEL_PATH=/path/to/dir lamflow kernels --json --contracts`.
     Confirm your kernel appears with `status: "declared"` (or `"dynamic"`) and
     never `"error"`.
5. **Declare & verify compatibility probes, manifest, and end-to-end execution (native plugins).**
   - Declare `min_lamflow_version` and any required post-base features both in
     `plugin.yaml` (`schema_version: 1`) and in the shared library via
     `LAMFLOW_DEFINE_KERNEL_PLUGIN_COMPAT_EX(...)` (guard with `#ifdef` when
     targeting SDK headers older than `0.11.0`).
   - Validate `plugin.yaml` with `lamflow plugin verify --manifest plugin.yaml --json`.
   - Confirm Core ABI **v6** (`LAMFLOW_ABI_VERSION == 6`), Plugin ABI **v3**
     (`LAMFLOW_KERNEL_PLUGIN_ABI_VERSION == 3`), unresolved host `lamflow_*`
     symbols (never link a second engine copy), run
     `LAMFLOW_KERNEL_PATH=/path/to/dir lamflow plugin doctor --json`, and execute
     a minimal graph with `lamflow check-config` and `lamflow run --json`.

## Universal invariants (all languages)

- **Callback-scoped handles:** `Context` and `Contract` are valid only during
  the callback invocation. Keep them inside the callback and call `Graph::close`
  only from outside kernel callbacks (calling it inside raises a deadlock-guard
  error).
- **Packet ownership and zero-copy CoW:**
  - `forward` / `Forward` clones a reference without copying payload bytes.
  - To mutate an input buffer in place without an extra copy, take ownership
    first (`take_input` / `TakeInput`) before calling `make_mutable` /
    `MakeMutable`.
  - Under the `batch` input policy, `input(i)`, `take_input(i)`, and
    `forward(i, o)` address item `0` only; iterate `0..input_count(i)` with
    `input_at`, `take_input_at`, and `forward_at`.
- **Valid contract/packet types only:** use built-ins (`1..=6`), `0` (`any`),
  or registered custom type IDs (`>= 16`); `LAMFLOW_TYPE_HOST_OBJECT` (`7`),
  reserved IDs `8..=15`, and unregistered custom IDs are rejected.
- **Timestamp bounds on filtered packets:** when `Process` consumes an input
  without emitting on an output port, call `set_next_bound` /
  `SetNextTimestampBound` so downstream `sync` consumers keep advancing instead
  of stalling.
- **Cooperative 1-to-N streaming (`continue_streaming` / `ContinueStreaming`):**
  non-source nodes with `max_in_flight == 1` may emit a token/chunk and call
  `continue_streaming()` so the engine flushes staged outputs immediately and
  re-invokes `Process` on the same input slot (`continuation_step()` increments
  from `0`). Ensure emitted timestamps remain strictly monotonic across steps
  (e.g. `max(prompt_ts, last_emitted_ts + 1)`). Test with `KernelRunner`'s
  `wants_continue()` + `continue_process()` loop.
- **Zero-downtime live options (`on_options_updated` / `OnOptionsUpdated`):**
  kernels that cache options in member fields can implement `on_options_updated`
  (Rust/Python) or `OnOptionsUpdated(Context&)` (C++ — auto-detected and
  registered via `LamFlowKernelHooks` / Plugin ABI v3 `register_kernel_hooks`).
  Validate new options before mutating state; returning an error/raising rolls
  back options and `options_version()` atomically with zero dropped frames. Never
  call `emit` or `set_next_bound` inside the hook. Test with `KernelRunner`'s
  `update_options` / `update_options_json` + `options_version`.
- **Mid-stream barge-in:** kernels using `continue_streaming()` can observe
  live `on_options_updated` / `OnOptionsUpdated` updates between continuation
  steps (e.g. an incremented generation ID or cancel flag) and return early to
  interrupt active LLM/TTS generation with zero graph restart.
- **Cross-plugin GPU zero-copy & Python DLPack:** pass GPU buffers across
  plugins without host copies via `LamFlowGpuBuffer` (`lamflow/gpu_buffer.hpp`,
  `lamflow.gpu.Buffer` custom packet type supporting Vulkan, OpenCL, DMA-BUF,
  `AHardwareBuffer`, `IOSurface`, and CUDA). In Python, exchange zero-copy
  buffers with PyTorch/JAX/CuPy via DLPack v0.8/v1.0 (`Buffer.from_dlpack` /
  `Buffer.__dlpack__`).
- **Unified core dynamic plugin loader:** C, C++, Rust, Python, Android JNI,
  and Apple Swift hosts all share the core Plugin ABI v3 loader
  (`lamflow_load_plugin`, `lamflow_load_plugin_ex`, `lamflow_verify_plugin`,
  `lamflow::LoadPlugin`, `lamflow.load_plugin`).
- **Stateless C ABI kernels:** in raw C `LamFlowKernelVTable`, set `create` to
  `NULL` for stateless kernels; a non-NULL `create` returning `NULL` is treated
  as construction failure (Core ABI v6 rule).
- **ABI stability (0.5.x–0.11.x):** Core ABI v6 and Plugin ABI v3 are frozen
  additive-only across `0.5.x`–`0.11.x`. Plugins built against `v0.5.0` headers
  run unchanged on all `0.5.x`–`0.11.x` hosts.

## References

- [references/rust-and-python.md](references/rust-and-python.md) — Open when
  writing or `KernelRunner`-testing Rust `lamflow::Kernel` implementations or
  Python `@lamflow.kernel` classes (exact trait/method signatures, NumPy
  zero-copy rules, GIL/`DelegatingExecutor` pattern).
- [references/cpp-plugins.md](references/cpp-plugins.md) — Open when authoring
  C++ `lamflow::Kernel` classes, declaring cross-toolchain custom packet types
  (`LAMFLOW_DECLARE_TYPE_NAME`), building out-of-tree Plugin ABI v3 / Core ABI
  v6 shared libraries on Linux/macOS/Windows, or running C++ `KernelRunner` and
  CLI plugin verification checks.
- **Out-of-tree starter & flagship examples:**
  [`lamflow/lamflow-plugin-template`](https://github.com/lamflow/lamflow-plugin-template)
  (5-minute CMake `lamflow_add_plugin()` starter),
  [`lamflow/lamflow-onnx`](https://github.com/lamflow/lamflow-onnx) (ONNX Runtime
  vision plugin + GPU zero-copy + same-YAML Python/CLI benchmark),
  [`lamflow/lamflow-ncnn`](https://github.com/lamflow/lamflow-ncnn) (NCNN Vulkan GPU
  zero-copy + Android `arm64-v8a` static SDK & YOLOv8n APK),
  [`lamflow/lamflow-whisper`](https://github.com/lamflow/lamflow-whisper) (Silero VAD +
  `whisper.cpp` streaming ASR plugin),
  [`lamflow/lamflow-llama`](https://github.com/lamflow/lamflow-llama) (`llama.cpp` +
  `libmtmd` streaming LLM/VLM plugin), and
  [`lamflow/lamflow-tts`](https://github.com/lamflow/lamflow-tts) (`sherpa-onnx`
  Kokoro/Piper/Matcha streaming TTS plugin with barge-in).
