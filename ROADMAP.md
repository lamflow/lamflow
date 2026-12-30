# LamFlow Roadmap

This roadmap defines where **lamflow** is headed from `v0.5.0` through `v1.0.0`, which architectural boundaries stay fixed, how platforms and backends are tiered, and where external contributors can make the highest impact.

## Product Thesis

LamFlow is a **lightweight, cross-language real-time dataflow-graph engine** built around a pure-Rust scheduler and a single stable C ABI (`lamflow/flow.h`).

The project focuses on a dual-track wedge:

1. **Core Product — Edge & Real-Time Multimodal / AI Inference Pipelines**
   - Prototype fast in Python (`@lamflow.kernel`, NumPy/DLPack zero-copy, `run_async`, `KernelRunner`) and deploy the **same declarative YAML graph** natively in C++, CLI, or mobile/embedded hosts using standard CMake/Cargo tooling and zero Python runtime on the target device.
   - Put hard real-time plumbing in the engine instead of user glue code: timestamp alignment, bounded per-port `input_queues` (`block` / `drop_oldest` / `drop_newest` / `latest`) and backpressure, deadline-bounded `batch`, multi-rate `sticky_inputs`, cooperative 1-to-N streaming (`continue_streaming`), `rate` pacing, `on_error: skip`, `type: route` confidence branching, inline `block` fusion, and zero-downtime live option updates.
2. **Developer & Agent Accelerator — Zero-Friction Distribution & Introspection Loop**
   - Make graphs and plugins machine-discoverable, installable in seconds, and self-diagnosable (`lamflow plugin`, `lamflow check-config --json`, static contract introspection, live `--ui` inspector, Chrome Trace, diagnostic DOT, and deterministic packet replay) so both human engineers and coding agents can author, verify, run, and tune real multimodal pipelines deterministically.

---

## Architectural Guardrails

- **Core ABI v6 & Plugin ABI v3 stability (`0.5.x` – `0.14.x`):** Core ABI v6 and Plugin ABI v3 remain strictly backwards-compatible (additive-only extensions via versioned C API additions and `LamFlowKernelPluginApi.struct_size`). Plugins compiled against `v0.5–v0.10` continue loading without recompilation; any breaking ABI cleanup (if ever required) is deferred to `v1.0.0`.
- **Lean core & zero-async CLI:** `lamflow-core` takes no network/HTTP dependencies. `lamflow-cli` stays free of async runtimes (`tokio`/`axum`): live `--ui` uses `std::net::TcpListener` with a single embedded zero-CDN page (strictly read-only by default; any future live control requires explicit opt-in), and `lamflow plugin` uses minimal synchronous pure-Rust crates exclusively inside `lamflow-cli`.
- **Thin core, out-of-tree heavy plugins:** The main repository keeps the pure-Rust core, C/C++ SDK headers, Python bindings, CLI, minimal zero-dependency plugins (`plugins/`), FFmpeg plugins, and GPU/OpenCV adapters. Heavy ML runtimes (`lamflow-onnx`, `lamflow-ncnn`, `lamflow-whisper`, `lamflow-llama`, `lamflow-tts`) live **out-of-tree** as Plugin ABI v3 shared/static libraries so contributors never need to compile the full monorepo to build or ship kernels.
- **Plugin authoring as the primary contributor runway:** Writing an out-of-tree kernel plugin with `KernelRunner` tests and the `lamflow-dev` skill is the fastest, lowest-friction way to contribute to LamFlow.
- **Dual agent skill split:**
  - `lamflow` (`.agents/skills/lamflow/`) stays compact and focused on authoring, validating, running, and profiling YAML graphs with the CLI.
  - `lamflow-dev` (`.agents/skills/lamflow-dev/`) focuses on authoring Rust/C++/Python kernels, `KernelRunner` testing, Plugin ABI v3 verification, and out-of-tree packaging.

---

## Platform & Backend Support Tiers

To maintain high reliability with a lean core team and give contributors clear ownership opportunities, platforms and backends are explicitly tiered (see [`docs/support-tiers.md`](docs/support-tiers.md) for the full artifact and CI matrix):

| Tier | Scope | Maintenance Commitment |
|---|---|---|
| **Tier 1 (Primary)** | **Linux** (`x86_64`, `aarch64`), **macOS** (`arm64`), **Windows** (`x64` SDK & wheels), and **Android (`arm64-v8a`)** — Rust core, C/C++ SDK, Python wheels, CLI, bundled base/image + FFmpeg 7.x plugins, OpenCV & Vulkan adapters, and CI-verified Android Prefab AAR / CameraX / NCNN YOLOv8n real-time APKs | Full CI coverage, first-class docs, flagship demos, release artifacts, and reproducible benchmarks |
| **Tier 2 (Community / CI Baseline)** | Windows companion plugin packaging & hardware capture, OpenCL adapter, iOS (`CLamFlow.xcframework` / SwiftPM) & HarmonyOS real-camera/inference demos | Existing CI build and core/contract regressions kept green; deeper demos, packaging, and device-specific optimizations tracked as `help wanted` community contributions |

---

## Active 5-Phase Track to `v1.0.0`

Live progress is tracked in [GitHub Milestones](https://github.com/lamflow/lamflow/milestones) and governed by [`lamflow/.github/docs/ENGINEERING_GOVERNANCE.md`](https://github.com/lamflow/.github/blob/main/docs/ENGINEERING_GOVERNANCE.md).

| Phase | Target Version | Milestone | Focus & Exit Criteria |
|---|---|---|---|
| **Phase 1** *(Completed — `v0.11.0`)* | `v0.11.x` | [Milestone #9 — Stability & Release Governance](https://github.com/lamflow/lamflow/milestone/9) | Pre-publish Required compatibility gate (`stage-release -> compat-matrix -> publish`, [#650](https://github.com/lamflow/lamflow/issues/650)), live RC pass/failure/missing-artifact drills ([#654](https://github.com/lamflow/lamflow/issues/654), closed), SLSA Build Provenance attestations (verified on `v0.11.0-rc.2`), strict SemVer 2.0.0 & end-to-end plugin compatibility enforcement ([#649](https://github.com/lamflow/lamflow/issues/649)), and automated per-release qualification reports (`release-qualification-<tag>.md`). |
| **Phase 2** *(Completed — `v0.12.0`)* | `v0.12.0` | [Milestone #10 — Plugin Ecosystem](https://github.com/lamflow/lamflow/milestone/10) | Graduated all 5 official plugins (`lamflow-onnx`, `lamflow-ncnn`, `lamflow-whisper`, `lamflow-llama`, `lamflow-tts`) to Required release checks ([#660](https://github.com/lamflow/lamflow/pull/660)), adopted optional C ABI compatibility probes across all 6 plugin repos & `lamflow-plugin-template`, synced feature metadata in `plugins.json` ([#661](https://github.com/lamflow/lamflow/pull/661)), and shipped `lamflow plugin upgrade` / offline `rollback` / `doctor` ([#659](https://github.com/lamflow/lamflow/pull/659)). |
| **Phase 3** *(Completed)* | `v0.13.0` | [Milestone #11 — Runtime Production Ready](https://github.com/lamflow/lamflow/milestone/11) | Unified production telemetry (`/healthz`, `/readyz`, aligned Prometheus & OTLP/JSON, `--metrics-out`, `SIGTERM` graceful shutdown, [#662](https://github.com/lamflow/lamflow/pull/662)), backpressure/lossy/fault-isolation/reset/Scheduler-v2 RSS soak & TSan/ASan concurrency stress certification ([#663](https://github.com/lamflow/lamflow/pull/663)), and native A/V capture reconnect, `MediaMux` `POST_STREAM` fix, sustained `lavfi` capture+mux soak, and full core benchmark CI smoke ([#664](https://github.com/lamflow/lamflow/pull/664)); physical Apple/HarmonyOS/V4L2 device soak remains tracked in [#534](https://github.com/lamflow/lamflow/issues/534). |
| **Phase 4** *(Completed)* | `v0.14.0` | [Milestone #12 — Studio & Runtime Deep Integration](https://github.com/lamflow/lamflow/milestone/12) | Formalized `lamflow studio` local companion protocol `v1.1.0` ([`docs/studio-protocol.md`](docs/studio-protocol.md), [`docs/studio-protocol.schema.json`](docs/studio-protocol.schema.json), [#665](https://github.com/lamflow/lamflow/pull/665)) with major-version range negotiation, Core/Plugin ABI & sandbox metadata, static kernel port contracts (`/v1/kernels`), installed plugin compatibility inventory (`/v1/plugins`), `/v1/check-config` Graphviz DOT + sandbox checks, per-job Prometheus metrics & reproducible YAML (`/v1/jobs/:id/{metrics,yaml}`), and SSE `Last-Event-ID` resume; integrated end-to-end into [LamFlow Studio](https://github.com/lamflow/studio) ([studio#3](https://github.com/lamflow/studio/pull/3)) with readiness diagnostics, live native YAML Playground CLI validation, and Chrome Trace Node Latency visualization. |
| **Phase 5** *(Next)* | `v1.0.0` | [Milestone #13 — Ecosystem & Long-Term Compatibility](https://github.com/lamflow/lamflow/milestone/13) | Lock LTS ABI & support-tier commitments, finalize deprecation/migration policy, complete ecosystem plugin certification, and ship `v1.0.0` General Availability. |

- **Production qualification & hardware soak gate** ([#534](https://github.com/lamflow/lamflow/issues/534)): physical 4-GPU qualification, YAML/FFmpeg malformed fuzz corpora, calibrated benchmark gating, and required ASan/Miri + TSan gates are in place ([`docs/qualification-report.md`](docs/qualification-report.md)); remaining hardware soak items are scheduled under Phase 3 (`v0.13.0`).

---

## Completed Milestones (`v0.5.0` – `v0.10.0`)

- **Milestone 1 — [v0.5.0: Stable Core & ABI v6 Baseline](https://github.com/lamflow/lamflow/milestone/1)** *(Completed)*: Locked Core ABI v6 / Plugin ABI v3, closed audit trackers (#237/#238/#276), added contributor foundations (#523), and published `v0.5.0` across crates.io, PyPI, and GitHub Releases (#524).
- **Milestone 2 — [v0.5.1: Agent & CLI Introspection Loop](https://github.com/lamflow/lamflow/milestone/2)** *(Completed)*: Shipped CLI `--trace` / `--diag-dot` (#525), static contract probing via `lamflow kernels --json --contracts` (#526), and dual agent skills `lamflow` + `lamflow-dev` (#527).
- **Milestone 3 — [v0.6.0: Out-of-Tree Plugin Ecosystem & ONNX Vision Benchmark](https://github.com/lamflow/lamflow/milestone/3)** *(Completed)*: Published `lamflow/lamflow-plugin-template` (#528) and flagship `lamflow/lamflow-onnx` real-time vision benchmark proving Python-to-native same-YAML parity (#529).
- **Milestone 4 — [v0.6.x – v0.7.0: Community Launch, Domain Plugins & Mobile Verification](https://github.com/lamflow/lamflow/milestone/4)** *(Completed)*: Launched zero-dependency docs portal & engineering deep dive (#530), shipped in-repo `lamflow-jsonl` / `lamflow-image` / `lamflow-rtsp`, OpenCL kernels, Windows FFmpeg MSVC support, Prometheus metrics, Docker/systemd deployment, out-of-tree `lamflow/lamflow-whisper` & `lamflow/lamflow-ncnn`, and CI + physical-device Android `arm64-v8a` verification (CameraX, YOLOv8n 30 FPS Vulkan/CPU APK, Mali Vulkan/OpenCL, Whisper).
- **Milestone 5 — [v0.8.0: Multimodal Runtime & Zero-Friction Ecosystem](https://github.com/lamflow/lamflow/milestone/5)** *(Completed)*: Shipped Core Scheduler v2 (`sticky_inputs`, deadline-bounded `batch(max_wait_ms)`, cooperative `continue_streaming`, #579/#589), prebuilt official plugins + static `plugins.json` catalog (#580), CLI plugin manager `lamflow plugin` (#581/#590), read-only live Web Inspector `lamflow run --ui` (#582/#591), out-of-tree `lamflow/lamflow-llama` + "See + Hear + Think" multimodal demo (#583), and Android `arm64-v8a` Tier 1 graduation (#584/#588).
- **Milestone 6 — [v0.9.0: Zero-Copy GPU, Mobile SDK, Control Plane & Unified Plugin Host](https://github.com/lamflow/lamflow/milestone/6)** *(Completed)*: Shipped cross-plugin `LamFlowGpuBuffer` zero-copy contract + `VideoDecodeHw` (#585/#594), first-class Android Prefab AAR & Apple `CLamFlow.xcframework` (#586/#596), zero-downtime live control plane (#587/#597), core deepening & unified `plugin_host` (#598/#599), mobile SDK live-options/plugin API parity (#600/#610), `v0.9.0` publish across GitHub Releases, PyPI, and crates.io (#601/#612), and companion plugin registry update indexing `onnx`/`ncnn`/`whisper`/`llama`/`tts` (#620).
- **Milestones 7 & 8 — [v0.10.0: Live Control UI, GPU Zero-Copy, Full-Platform Distribution, Multimodal Runtime, Replay & DLPack](https://github.com/lamflow/lamflow/milestone/7)** *(Completed — shipped together in `v0.10.0`)*: Shipped opt-in `--ui-control` (#602/#611), Vulkan `Image::Borrow` zero-copy & real-silicon GPU benchmarks (#603/#613), `linux-aarch64` & `windows-x64` wheels/SDKs + 5 companion plugins across 4 platforms (#604/#614/#623), SHA-256 installers + `homebrew-tap` + `lamflow-apple` (#605/#615/#630), Python DLPack v0.8/v1.0 (#608/#616), deterministic `lamflow-record` replay/diff (#607/#617), mid-stream barge-in + `lamflow-realtime-sinks` + `lamflow-tts` + out-of-the-box Voice Assistant & RTSP starter kits (#606/#618/#632), iOS AVFoundation & HarmonyOS CameraKit real-time vision demos (#625/#627/#631), 4-GPU qualification + fuzz corpora (#622), and required ASan/Miri CI gate (#624).

---

## Explicit Non-Goals

To stay fast, deterministic, and maintainable, LamFlow explicitly avoids:

- **Distributed / multi-process cluster orchestration** — LamFlow is a single-process, multi-threaded embedded dataflow engine (see [`docs/design.md`](docs/design.md)).
- **Bundling heavy ML runtimes into the core repository** — inference backends belong in out-of-tree plugins speaking Plugin ABI v3.
- **Breaking Core ABI v6 during `0.5.x` – `0.14.x`** — binary stability is a prerequisite for a healthy external plugin ecosystem.
- **Pulling async runtimes (`tokio`/`axum`) or implicit network calls on `lamflow run` into the CLI** — runtime execution stays deterministic, lean, and offline-safe.
