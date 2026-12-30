# Production readiness

## Performance benchmarks

Run the Rust benchmark suites from `lamflow/core`:

```sh
cargo bench --bench packet
cargo bench --bench dispatch
cargo bench --bench throughput
cargo bench --bench route_metadata
```

`route_metadata` measures:

- metadata lookup, key enumeration, and metadata-only copy-on-write;
- `type: route` first/all mode throughput;
- route predicate cost as rule count grows from 1 to 16.

Use Criterion's saved reports for regression tracking. Compare the same profile, CPU governor,
thread count, and payload sizes; benchmark numbers from different machines are not directly
comparable.

The production Python example also exercises the complete path:

```sh
PYTHONPATH=.pydeps:lamflow/python python3 \
  lamflow/examples/python/production_route_async/production_route_async.py
```

## Cross-language metadata API

| Capability | Rust | C | C++ | Python |
| --- | --- | --- | --- | --- |
| Set scalar/string | `Packet::set_metadata` | `lamflow_packet_set_metadata_*` | `Packet::SetMetadata` | `Packet.set_metadata` |
| Read scalar/string | `metadata_value` | `lamflow_packet_metadata_*` | `Packet::Metadata` | `Packet.metadata` |
| Test key existence | `has_metadata` | `lamflow_packet_has_metadata` | `Packet::HasMetadata` | `Packet.has_metadata` |
| Remove key | `remove_metadata` | `lamflow_packet_remove_metadata` | `Packet::RemoveMetadata` | `Packet.remove_metadata` |
| Enumerate keys | `metadata_keys` | `metadata_count/key_at` | `Packet::MetadataKeys` | `Packet.metadata_keys` |

The C ABI `LamFlowPacket` layout is unchanged. Metadata is stored in a separate copy-on-write map;
adding, removing, or enumerating metadata never copies the payload.

Supported values are bool, signed 64-bit integer, double, and UTF-8 string. Metadata setters require
an owned engine packet. Borrowed input packets should be copied or taken before mutation.

## Diagnostics and operation

Use static validation before deployment:

```sh
lamflow check-config graph.yaml --json
lamflow check-config graph.yaml --dot > plan.dot
```

For self-contained CLI runs, export runtime diagnostic DOT, Prometheus metrics, and a Chrome Trace directly from `lamflow run`:

```sh
lamflow run graph.yaml --trace trace.json --diag-dot diag.dot --metrics-out metrics.prom --json
```

`--trace <path>` automatically enables a bounded trace ring (`65536` entries) when `trace_capacity` is unset in YAML (or preserves an explicit `trace_capacity`); `--diag-dot <path>` and `--metrics-out <path>` automatically enable `stats: full` when no stats level is configured. All three artifacts are still written on controlled runtime failures and `SIGTERM`/`SIGINT` cancellation so you can inspect failure timelines, backpressure, and termination state.

Use runtime diagnostics from host code during a canary run:

```python
graph.to_dot(lamflow.DotView.DIAGNOSTICS)
```

The diagnostic graph includes queue/backpressure state, executor saturation, route rule hit counts,
default/unmatched/drop/error counters, missing metadata observations, and predicate evaluation errors.

### Execution timeline (Chrome trace)

The diagnostic DOT above aggregates timing (total/max/percentile per node). To see a *timeline* — which
node ran when, on which worker thread, and for how long — enable a bounded per-invocation trace ring and
export it as Chrome Trace Event Format:

```yaml
trace_capacity: 4096   # bounded event-ring size in entries; 0 = off (default)
```

```python
open("trace.json", "w").write(graph.to_chrome_trace())   # open in chrome://tracing or perfetto
```

Every Initialize/BeginRun/Process/EndRun/Shutdown callback records one span; the ring drops the oldest entry when full, so memory
stays bounded — the capacity is in *entries*, and one span is 40 bytes, so 4096 entries is about 160 KB.
Enabling it forces `stats: full` (per-call timing is required), so it is a profiling aid,
not a steady-state production setting. The same export is available from C
(`lamflow_graph_to_chrome_trace`) and the Rust `Graph`. With tracing off, the exporter returns a valid
empty trace.

Recommended production checks:

1. Keep `input_queues.packets` bounded for every real-time branch.
2. Set `stats: basic` by default; use `stats: full` for latency/CoW investigations.
3. Add a `default` route or explicitly choose `unmatched: drop/error`.
4. Export diagnostic DOT at startup, during a canary, and after shutdown.
5. Close graph inputs before `wait_done`; use `run_async`/`events` in asyncio applications.

## Failure triage

- **High queue depth / blocked ports**: increase downstream capacity only after checking executor
  saturation; otherwise reduce input rate or configure a lossy `input_queues` overflow policy (`drop_oldest`, `drop_newest`, or `latest`).
- **Route unmatched grows**: inspect metadata keys and types with `Packet.metadata_keys()` and
  compare the condition summary in `check-config --json`.
- **Predicate evaluation errors**: verify numeric comparisons use i64/f64 and `contains` uses strings.
- **Async task cancellation**: cancel the graph, wait for the configured grace period, then call
  `close()` as the synchronous final cleanup fallback.
- **Cross-language metadata mismatch**: keep values within the four language-neutral types and avoid
  host objects; the packet payload remains a separate zero-copy object.


## Single-host deployment

Maintained Docker and systemd reference files, a finite smoke-test graph, and a deterministic static validation script are available in [`deploy/single-host/`](../deploy/single-host/README.md). The examples preserve the in-process Runtime model, use standard `SIGTERM` graceful shutdown (`cancel()` + drain + `shutdown()`), and keep process supervision in the host/container layer. When live HTTP probes and metrics scraping are desired on a long-running CLI workload, pass `--ui 127.0.0.1:8080` (read-only by default) to expose `/healthz`, `/readyz`, `/metrics`, and `/api/otlp/metrics`.


## Host-facing health and readiness contract

LamFlow exposes lifecycle and diagnostic primitives; the embedding application owns the health endpoint, supervisor integration, readiness policy, and any external dependency checks. The Core does not run an HTTP server and the one-shot CLI is not a live health service.

### Signals and ownership

Keep three independent signals rather than collapsing them into one boolean:

1. **Liveness (host-owned):** whether the process and its control/event loop are responsive. A graph state of `Running` is not proof that the host event loop is responsive, and a blocked native callback cannot be forcibly preempted by LamFlow.
2. **Readiness (host-owned, informed by Runtime):** whether the host is prepared to accept new work. Require successful configuration/plugin preflight, graph construction, required external dependency checks, and a successful `Graph::start()`. Clear readiness before reset, drain, cancellation, or final shutdown. A graph that has completed or is draining is not ready for new work.
3. **Runtime condition (Runtime-reported):** lifecycle state, run termination, cleanup report, and queue/node diagnostics. These explain what the graph is doing; they do not replace process liveness.

### State mapping

Rust exposes `Graph::state()` / `State`; the stable C ABI exposes `lamflow_graph_state()` / `LamFlowGraphState`. The C numeric values are part of the existing ABI:

| Runtime state | C value | Suggested host interpretation |
|---|---:|---|
| `Created` | 0 | Not ready; the C handle has not yet been initialized with a graph. |
| `Initialized` | 1 | Graph constructed and configuration/contract validation passed, but `start()` has not successfully completed. Not ready. |
| `Running` | 2 | `start()` completed successfully and the run is active. Eligible for readiness if host-owned prerequisites also pass. |
| `Draining` | 3 | Inputs are closed while queued/in-flight work drains. Liveness may remain healthy; not ready for new work. |
| `Terminated` | 4 | Run is terminal. Classify it using the immutable termination reason; never infer success from this state alone. |

The Rust `Graph::from_config` path creates an `Initialized` graph. Kernel `Initialize` and `BeginRun` callbacks execute as part of `start()`; therefore construction alone is not readiness. A failed `start()` must leave the host not-ready and preserve the returned startup error. A fatal kernel `Initialize` / `BeginRun` failure is terminal for that graph instance; build a new graph rather than assuming `reset()` can recover it. Correctable precondition failures (for example, a missing required side packet) may be fixed and `start()` retried where the API permits.

### Termination and cleanup are separate

Rust exposes `Graph::termination() -> Option<RunTermination>` and `Graph::cleanup_report()`. The first termination claim is immutable for that run:

- `Normal`: graph completed normally.
- `Error(error)`: graph terminated because of its primary runtime error.
- `Cancelled`: cancellation won the termination race.

Cleanup failures are collected independently in `CleanupReport` (for example, `EndRun` or `Shutdown` callback failures). Do not overwrite a primary `Error` or `Cancelled` result with a cleanup error, and do not report a normal completion as fully clean if the cleanup report is non-empty. Hosts should publish both fields separately, for example `termination=normal` and `cleanup_failures=1`.

The stable C ABI provides corresponding surfaces: `lamflow_graph_termination()` with `LAMFLOW_TERMINATION_NORMAL/ERROR/CANCELLED` (returning `LAMFLOW_ERR_WOULD_BLOCK` until a termination reason has been claimed), `lamflow_graph_cleanup_report_json()`, and `lamflow_graph_last_error()`. Strings returned through `error_out` and `lamflow_graph_cleanup_report_json()` point to thread-local engine-owned buffers that are overwritten by subsequent calls on the same thread; copy them if they must outlive the call. Use `lamflow_graph_last_error()` for graph-associated diagnostics; `lamflow_last_error()` is thread-local and is not a substitute for reading an error produced on a worker thread.

### Backpressure is not automatically failure

The public graph states do not contain a separate `Backpressured` state. A graph may remain `Running` while bounded queues apply backpressure or a producer waits for downstream capacity. Treat that as a runtime condition, not an automatic failure or liveness failure. Hosts may expose a degraded condition or withdraw readiness only under an explicit workload-specific policy (for example, sustained queue saturation beyond an operational threshold).

Use existing diagnostics rather than inventing a second status counter: Rust diagnostic DOT via `Graph::to_dot_with_view(DotView::Diagnostics)`; C node/queue statistics such as `lamflow_graph_node_stats()`, queue-depth and dropped-count queries; and the existing total-queued/backpressure fields. `wait_until_idle_timeout()` reports a momentary absence of in-flight work; it does not mean the graph is complete, the host is live, or the graph is ready.

### Start, reset, drain, and shutdown transitions

- **Build:** after `Graph::from_config`, state is `Initialized`; keep readiness false.
- **Start:** set readiness false while `start()` runs. Set it true only after `start()` returns `Ok(())`, state is `Running`, and host-owned prerequisites pass. If startup fails, keep readiness false and record the startup error plus any cleanup report.
- **Drain/cancel:** withdraw readiness before closing inputs or calling `cancel()`. Cancellation stops scheduling new work but does not preempt a callback already executing. Wait for completion before assuming the graph is quiescent.
- **Reset:** `reset()` requires a terminated, idle graph and clears per-run state/statistics. Withdraw readiness before calling it; a successful reset returns to `Initialized`, not ready. Re-run `start()` and repeat host prerequisite checks before publishing readiness again. Reset is not available after final instance shutdown or a failed lifecycle initialization.
- **Shutdown:** withdraw readiness first. `shutdown()` cancels an active run if necessary, waits for it to drain, then performs final instance cleanup. Publish the primary termination and cleanup report separately. A graph that has undergone final shutdown cannot be started again; construct a new graph.

### Embedding-host example (Rust)

This example shows classification using existing public APIs; the host still owns liveness and external dependency checks:

```rust
use lamflow::{Graph, RunTermination, State};

fn graph_condition(graph: &Graph) -> &'static str {
    match graph.state() {
        State::Created => "not_ready",
        State::Initialized => "starting_not_ready",
        State::Running => "running",
        State::Draining => "draining_not_ready",
        State::Terminated => match graph.termination() {
            Some(RunTermination::Normal) => "completed",
            Some(RunTermination::Cancelled) => "cancelled",
            Some(RunTermination::Error(_)) => "failed",
            None => "terminal_reason_unavailable",
        },
    }
}

// Host lifecycle outline:
// 1. Check config, load required plugins, and check external dependencies.
// 2. Build Graph; keep readiness=false while state is Initialized.
// 3. Call graph.start(); on Err, keep readiness=false and report the startup
//    error separately from graph.cleanup_report().
// 4. Publish readiness only after start() succeeds and state is Running.
// 5. Before drain/reset/shutdown, withdraw readiness. After reset, start again
//    before publishing readiness for the next run.
// 6. On termination, publish graph.termination() and graph.cleanup_report()
//    as separate fields.
```

### CLI boundary and telemetry endpoints

`lamflow check-config graph.yaml --json` is a static preflight, not a live readiness probe. `lamflow run graph.yaml --json` reports the outcome of one self-contained execution after it finishes (including separate `summary.termination` and `summary.cleanup_failures` fields); do not use a second `lamflow run` invocation as a health check for an already-running graph.

Pull-based Prometheus and OpenTelemetry OTLP/JSON metrics plus liveness/readiness probes are provided without adding any hot-path scheduler overhead:

- **CLI live server (`lamflow run --ui [addr]`):** read-only by default, serving `GET/HEAD /healthz` (`200 OK` liveness), `GET/HEAD /readyz` (`200 OK` only when `state == "running"` and `last_error == null`, otherwise `503 Service Unavailable`), `GET/HEAD /metrics` (Prometheus exposition v0.0.4), and `GET/HEAD /api/otlp/metrics` (OpenTelemetry OTLP/HTTP JSON v1).
- **CLI one-shot export (`lamflow run --metrics-out <path>`):** writes the final Prometheus v0.0.4 snapshot at run completion, failure, or `SIGTERM`/`SIGINT` cancellation.
- **Python embedding host (`lamflow.metrics`):** `render_prometheus()`, `render_otlp_metrics()`, and `PrometheusExporter.serve()` serving `/metrics`, `/api/otlp/metrics`, `/healthz`, and `/readyz`.
