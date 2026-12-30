# LamFlow Studio Companion Protocol (`v1.2.0`)

`lamflow studio` exposes a versioned, loopback-first HTTP + Server-Sent Events (SSE) companion protocol so browser workbenches (such as [LamFlow Studio](https://github.com/lamflow/studio)) and external tools can inspect installed kernels/plugins, validate graphs with `lamflow check-config`, execute native pipelines, and retrieve Chrome Trace, Graphviz DOT, Prometheus metrics, and reproducible YAML artifacts.

## 1. Architecture & Separation of Concerns

In accordance with LamFlow organization governance:

- **`lamflow/lamflow` (Runtime)** owns deterministic graph validation, execution, ABI/plugin loading, and the stable `lamflow studio` HTTP/SSE protocol contract. `lamflow/core` remains free of UI/frontend dependencies.
- **`lamflow/studio` (Workbench)** is a browser client that negotiates protocol compatibility and feature capabilities dynamically against any compatible `lamflow studio` server, while keeping browser-only WASM/WebGPU execution independent when no companion engine is attached.

Formal payload definitions live in [`docs/studio-protocol.schema.json`](./studio-protocol.schema.json).

---

## 2. Protocol Negotiation & Versioning

Every JSON response carries `X-LamFlow-Protocol-Version: 1.2.0`. Clients may send `X-LamFlow-Client-Protocol: <semver>` on requests.

### Handshake Flow

1. Client calls unauthenticated `GET /v1/health`.
2. Client verifies that the server's supported major version range `[min_protocol_version, max_protocol_version]` (defaulting to `[protocol_version, protocol_version]` on `1.0.x` servers) overlaps the client's supported major range.
   - If the major ranges do **not** overlap, the client **must fail closed** with an actionable upgrade/downgrade diagnostic rather than issuing incompatible calls.
3. Client inspects `protocol_features` (falling back to `v1.0` baseline capabilities when omitted on older servers) to enable optional `v1.1` features safely without version-number hardcoding.
4. Client calls authenticated `GET /v1/capabilities` to retrieve full kernel contracts, installed plugin inventory, ABI versions, host features, and sandbox policy.

### Versioning Policy

- **Major bump (`/v2/...`, `protocol_version: 2`)**: breaking request/response changes or removed endpoints.
- **Minor bump (`1.x.0`)**: strictly additive fields, optional query/body parameters, or new endpoints guarded by `protocol_features`. Existing `1.0` / `1.1` clients continue working unmodified.

### `protocol_features` Flags (`1.2.0`)

| Flag | Meaning |
| --- | --- |
| `check_config` | `POST /v1/check-config` validates YAML + task parameters via `lamflow check-config --json`. |
| `check_config_dot` | `POST /v1/check-config` accepts `"include_dot": true` and returns Graphviz `dot` plus `sandbox` check metadata. |
| `kernel_contracts` | `/v1/capabilities` and `GET /v1/kernels` include statically probed port contracts (`inputs`, `outputs`, `required_side_packets`). |
| `plugins` | `/v1/capabilities` and `GET /v1/plugins` expose installed plugin metadata and host ABI/feature compatibility status. |
| `sse_events` | `GET /v1/jobs/:id/events` streams `status`, `log`, `done`, `error`, and `cancelled` SSE frames with monotonic `id`. |
| `sse_last_event_id` | `GET /v1/jobs/:id/events` honors `Last-Event-ID` header and `?after_event_id=<N>` query parameter for loss-free reconnect resume. |
| `job_metrics` | Jobs collect Prometheus v0.0.4 metrics via `--metrics-out` and serve them at `GET /v1/jobs/:id/metrics`. |
| `job_trace` | Jobs collect Chrome Trace JSON via `--trace` and serve it at `GET /v1/jobs/:id/trace`. |
| `job_diag_dot` | Jobs collect Graphviz DOT diagnostics via `--diag-dot` and serve it at `GET /v1/jobs/:id/diag-dot`. |
| `job_yaml` | Jobs serve the exact executed `graph.yaml` at `GET /v1/jobs/:id/yaml` for CLI reproducibility. |
| `range_download` | Job output and artifacts support HTTP `Range` / `206 Partial Content` seeking. |
| `upload_delete` | `DELETE /v1/uploads/:id` deletes a staged input file from the workspace. |
| `multi_upload` | `POST /v1/jobs` accepts `uploads: { "<key>": "<upload_id>" }` to stage multiple named upload files (e.g., `input` video + `audio_input` track) under sandbox isolation. |

---

## 3. Security & Sandbox Boundary

- **Loopback by default**: binds `127.0.0.1:8787` unless `--host` is explicitly overridden.
- **Per-session token authentication**: all routes except `GET /v1/health` and `OPTIONS` require constant-time verified token via `Authorization: Bearer <token>`, `X-LamFlow-Token: <token>`, or `?token=<token>` (for browser `EventSource` / `<video src>`), unless started with `--no-auth`.
- **Origin allowlist & Chrome Private Network Access (PNA)**: only `https://lamflow.github.io`, loopback origins (`localhost`, `127.0.0.1`, `[::1]`), and explicit `--allow-origin` entries are permitted; disallowed origins receive `403 Forbidden`. Preflight responses advertise `Access-Control-Allow-Private-Network: true`.
- **Sandboxed YAML paths**: unless started with `--allow-host-paths`, `POST /v1/jobs` rejects absolute paths, parent-directory traversal (`..`), and Windows drive prefixes inside `path`, `include`, `file`, `input_path`, and `output_path` fields, and strips client `params` matching any placeholder used in those path-bearing fields; job inputs must arrive via `POST /v1/uploads` bound through `upload_id` or `uploads`.
- **No host path leakage in plugin inventory**: `plugins` entries in `/v1/capabilities` and `/v1/plugins` omit host filesystem install directories.

---

## 4. Endpoint Reference (`/v1`)

### `GET /v1/health` (Unauthenticated)

Returns liveness and protocol/ABI negotiation metadata:

```json
{
  "ok": true,
  "service": "lamflow-studio",
  "protocol_version": 1,
  "min_protocol_version": 1,
  "max_protocol_version": 1,
  "protocol_semver": "1.2.0",
  "core_abi_version": 6,
  "plugin_abi_version": 3,
  "protocol_features": ["check_config", "check_config_dot", "kernel_contracts", "plugins", "sse_events", "sse_last_event_id", "job_metrics", "job_trace", "job_diag_dot", "job_yaml", "range_download", "upload_delete", "multi_upload"],
  "version": "0.11.0",
  "auth_required": true
}
```

### `GET /v1/capabilities` (Authenticated)

Returns full runtime identity, ABI versions, host feature list, registered kernels with statically probed port contracts, installed plugins with compatibility status, external tool probes (`ffmpeg` / `ffprobe`), sandbox configuration, and `active_jobs`.

### `GET /v1/kernels[?contracts=1|0]` (Authenticated)

Returns registered kernels. Static port contracts (`contract`) are included by default; pass `?contracts=0` for lightweight name/language-only listings.

### `GET /v1/plugins` (Authenticated)

Reads the local plugin store (`$LAMFLOW_PLUGIN_HOME/installed.json`) live and returns each installed plugin's version, ABI, declared `min_lamflow_version`, `required_features`, `kernels`, `present`, `compatible`, and `compatibility_error`.

### `POST /v1/check-config` (Authenticated)

Request body:

```json
{
  "yaml": "nodes: ...",
  "params": { "input": "in.mp4", "output": "out.mp4" },
  "include_dot": true
}
```

Runs `lamflow check-config --json` (and optionally `--dot` when `include_dot: true` and validation succeeds). Returns `200 OK` on valid graphs or `422 Unprocessable Entity` on invalid graphs, always enriched with `sandbox: { allow_host_paths, ok, error }`.

### `POST /v1/uploads` & `DELETE /v1/uploads/:id` (Authenticated)

- `POST /v1/uploads`: streams raw request body up to `--max-upload-mb` (default 512 MB), naming the file via `X-File-Name` header or `?filename=` query param. Returns `201 Created` with `upload_id`.
- `DELETE /v1/uploads/:id`: deletes the staged file from the workspace and returns `200 OK` (`404` if unknown).

### `POST /v1/jobs` & `GET /v1/jobs` (Authenticated)

- `POST /v1/jobs`: submits a native execution job (`pipeline`, `yaml`, optional `upload_id` and/or `uploads: { "<param_key>": "<upload_id>" }`, `output_name`, `params`, `trace`, `diag_dot`, `metrics`). Returns `202 Accepted` with the initial job snapshot.
- `GET /v1/jobs`: lists all jobs in the current session, newest first.

### `GET|DELETE /v1/jobs/:id` (Authenticated)

- `GET /v1/jobs/:id`: returns current job status, logs, summary, diagnostics, output metadata, and artifact availability flags (`trace_available`, `diag_dot_available`, `metrics_available`, `yaml_available`).
- `DELETE /v1/jobs/:id[?purge=1]`: cancels an active job; with `purge=1` on a terminal job, removes the job directory and unregisters the job.

### `GET /v1/jobs/:id/events[?after_event_id=<N>]` (Authenticated, SSE)

Streams Server-Sent Events with monotonic numeric `id`:
- `status`: lifecycle & progress updates
- `log`: stderr log lines emitted by `lamflow run`
- `done` / `error` / `cancelled`: terminal job snapshot, after which the server closes the stream

Clients reconnecting after a dropped connection pass either the standard HTTP `Last-Event-ID: <N>` header or `?after_event_id=<N>` query parameter to receive only events with `id > N`.

### Job Artifacts (Authenticated, HTTP Range Supported)

- `GET /v1/jobs/:id/output[?download=1]`: primary pipeline output file
- `GET /v1/jobs/:id/trace`: Chrome Trace JSON (`trace.json`)
- `GET /v1/jobs/:id/diag-dot`: Graphviz DOT diagnostics (`diag.dot`)
- `GET /v1/jobs/:id/metrics`: Prometheus v0.0.4 metrics (`metrics.prom`)
- `GET /v1/jobs/:id/yaml`: exact executed `graph.yaml`
