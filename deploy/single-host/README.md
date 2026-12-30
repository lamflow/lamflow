# Single-host deployment reference

This directory contains reference packaging for running an LamFlow CLI graph on one Linux host. It is an operations example, not a new LamFlow daemon or a Core feature.

## Scope and assumptions

- Use a released Linux CLI archive built for a compatible glibc baseline. Official Linux release archives are built on Ubuntu 24.04 (`glibc >= 2.38`, required by `liblamflow_cpp_plugin.so`), so the reference Dockerfile uses `ubuntu:24.04`; switch the base image only if you build the CLI and plugins against an older glibc.
- The CLI executable and its adjacent `kernels/` directory are a unit. The CLI loads bundled C++ kernels from that directory and optional native plugins from `LAMFLOW_KERNEL_PATH`.
- Keep graph configuration and plugin directories read-only to the service. Give the process write access only to its state/output directory.
- Native plugins execute with the host process's privileges. Apply the trust and provenance guidance in [docs/kernel-plugins.md](../../docs/kernel-plugins.md) before mounting plugins.
- The sample graph is intentionally finite: it copies line-oriented I64 records. A long-running service must use a graph whose source remains active (typically a trusted streaming plugin) or an embedding host that owns graph input/lifecycle. A finite graph exits with status 0 and is not restarted by `Restart=on-failure`.

## 1. Prepare a released CLI distribution

Download the Linux release archive from [LamFlow Releases](https://github.com/lamflow/lamflow/releases). Extract it and copy the executable and its adjacent kernel directory into `dist/`:

```sh
mkdir -p dist/kernels
# Adjust these source paths to the layout in the release archive.
install -m 0755 /path/to/release/bin/lamflow dist/lamflow
cp -a /path/to/release/bin/kernels/. dist/kernels/
```

Do not copy plugins from untrusted or user-writable locations. Keep the exact release archive, checksum, source tag, and plugin provenance with your deployment records.

## 2. Validate the reference files

From this directory:

```sh
sh scripts/validate.sh
```

If a compatible CLI is installed locally, set `LAMFLOW_BIN=/absolute/path/to/lamflow` to additionally run `check-config` and an isolated temporary `lamflow run` smoke test against the sample graph. The script performs deterministic static checks by default; it does not claim to execute Docker or systemd.

## 3. Docker

Build the runtime image after preparing `dist/`:

```sh
docker build -t lamflow-single-host:local .
```

Prepare host directories and sample data:

```sh
sudo install -d -m 0755 /etc/lamflow
sudo install -d -m 0750 /var/lib/lamflow
sudo install -d -m 0755 /opt/lamflow/plugins
sudo install -m 0644 examples/graph.yaml /etc/lamflow/graph.yaml
sudo install -m 0644 examples/input.txt /var/lib/lamflow/input.txt
sudo chown -R 10001:10001 /var/lib/lamflow
```

Run the finite smoke-test graph:

```sh
docker run --name lamflow-smoke \
  --init --restart=no --stop-timeout 30 \
  --read-only --tmpfs /tmp:rw,noexec,nosuid,size=64m \
  --cap-drop=ALL --security-opt=no-new-privileges:true \
  --user 10001:10001 \
  --mount type=bind,src=/etc/lamflow,dst=/etc/lamflow,readonly \
  --mount type=bind,src=/var/lib/lamflow,dst=/var/lib/lamflow \
  lamflow-single-host:local
```

For a persistent deployment, replace the sample graph with a long-running graph. With external plugins, use a command like this (omit the plugin mount and environment variable when they are not required):

```sh
docker run -d --name lamflow-service \
  --init --restart unless-stopped --stop-timeout 30 \
  --read-only --tmpfs /tmp:rw,noexec,nosuid,size=64m \
  --cap-drop=ALL --security-opt=no-new-privileges:true \
  --user 10001:10001 \
  --mount type=bind,src=/etc/lamflow,dst=/etc/lamflow,readonly \
  --mount type=bind,src=/var/lib/lamflow,dst=/var/lib/lamflow \
  --mount type=bind,src=/opt/lamflow/plugins,dst=/opt/lamflow/plugins,readonly \
  --env LAMFLOW_KERNEL_PATH=/opt/lamflow/plugins \
  lamflow-single-host:local
```

Ensure mounted state/output directories are writable by UID/GID 10001, and keep the plugin directory administrator-owned and non-writable by the workload. Docker's stop timeout is a hard upper bound: if the graph does not finish cleanup in time, the container runtime may force-kill it.

The image sets `STOPSIGNAL SIGTERM` (the CLI handles `SIGTERM`, `SIGINT`, and `SIGHUP` via graceful signal cancellation). Receiving a termination signal requests graph cancellation, waits for in-flight callbacks to drain, runs shutdown cleanup, and exports any requested `--trace` / `--diag-dot` / `--metrics-out` artifacts before exiting with code `130`. Do not assume cancellation can interrupt a native kernel callback that never returns.

## 4. systemd

Install the executable and its adjacent `kernels/` directory under `/usr/local/bin`, create a dedicated account and state/config directories, and install the unit:

```sh
sudo useradd --system --home-dir /var/lib/lamflow --shell /usr/sbin/nologin lamflow
sudo install -d -o root -g lamflow -m 0750 /etc/lamflow
sudo install -d -o lamflow -g lamflow -m 0750 /var/lib/lamflow
sudo install -d -o root -g root -m 0755 /opt/lamflow/plugins
sudo install -m 0755 dist/lamflow /usr/local/bin/lamflow
sudo install -d -o root -g root -m 0755 /usr/local/bin/kernels
sudo cp -a dist/kernels/. /usr/local/bin/kernels/
sudo rm -f /usr/local/bin/kernels/.gitkeep
sudo chown -R root:root /usr/local/bin/kernels
sudo install -m 0640 -o root -g lamflow examples/graph.yaml /etc/lamflow/graph.yaml
sudo install -m 0640 -o root -g lamflow examples/input.txt /var/lib/lamflow/input.txt
sudo install -m 0644 systemd/lamflow.service /etc/systemd/system/lamflow.service
```

If external plugins are required, install reviewed plugin files under `/opt/lamflow/plugins`, keep that directory administrator-owned and non-writable by the service account, then create `/etc/lamflow/lamflow.env`:

```sh
LAMFLOW_KERNEL_PATH=/opt/lamflow/plugins
```

Enable and inspect the service:

```sh
sudo systemctl daemon-reload
sudo systemctl enable --now lamflow.service
sudo systemctl status lamflow.service
sudo journalctl -u lamflow.service -f
```

Stop and restart it:

```sh
sudo systemctl stop lamflow.service
sudo systemctl start lamflow.service
sudo systemctl restart lamflow.service
```

For a container running a persistent graph, use `docker stop lamflow-service`, `docker start lamflow-service`, and `docker restart lamflow-service` to exercise the same lifecycle operations. Use `docker logs -f lamflow-service` to follow stdout/stderr.

The unit uses `KillSignal=SIGTERM` and a bounded `TimeoutStopSec=30s`. A normal stop requests cancellation and lets the CLI run its graph shutdown path. If that grace period expires, systemd may send SIGKILL; no cleanup guarantee is possible after forced termination. Increase the timeout only after measuring the graph's real shutdown behavior.

## 5. Exit status, logs, diagnostics, and health

The CLI documents these exit codes:

| Code | Meaning | Operational interpretation |
|---:|---|---|
| 0 | Success | The graph completed normally; a finite graph may exit immediately. |
| 1 | Configuration or runtime failure | Inspect stderr/journal and graph/plugin configuration. |
| 2 | Usage error | Fix the command or service configuration. |
| 130 | Interrupted | The CLI observed cancellation (`SIGTERM` / `SIGINT` / Ctrl-C). |

The CLI writes engine and kernel logs to stderr. With `--json`, the result summary is written to stdout; systemd captures both streams in journald. Docker captures both streams through its logging driver. Avoid sending secrets in task parameters because command lines and service definitions may be visible to operators.

For a canary or diagnostic run, add `--trace /var/lib/lamflow/trace.json --diag-dot /var/lib/lamflow/diag.dot --metrics-out /var/lib/lamflow/metrics.prom`. Trace storage is bounded by the CLI default when `trace_capacity` is unset; `--diag-dot` and `--metrics-out` enable full timing statistics when no stats level is configured. All three artifacts are also exported on controlled runtime failures or `SIGTERM`/`SIGINT` cancellation.

**Liveness is not readiness.** A running systemd unit or container process indicates only that the process exists. `lamflow check-config graph.yaml --json` is a static preflight: it checks graph configuration but does not prove that a live source, external service, device, or graph is ready. Do not configure `lamflow run` as a health check: it starts another graph execution rather than probing the existing one.

When running a long-lived CLI graph with `--ui 127.0.0.1:8080` (read-only by default), the CLI exposes live HTTP probes and pull-based telemetry on the same loopback listener:

- `GET /healthz` — process/inspector liveness (`200 OK` JSON)
- `GET /readyz` — graph readiness (`200 OK` only when `state == "running"` and `last_error == null`; `503 Service Unavailable` while initializing, draining, terminated, or failed)
- `GET /metrics` — Prometheus text exposition v0.0.4
- `GET /api/otlp/metrics` — OpenTelemetry OTLP/JSON v1 metrics snapshot

For an embedding host (Rust/C/C++/Python), expose health/readiness at the host layer using its own lifecycle and diagnostics (or Python's `lamflow.metrics.PrometheusExporter`, which serves `/metrics`, `/healthz`, `/readyz`, and `/api/otlp/metrics`). Keep that contract aligned with [docs/production-readiness.md](../../docs/production-readiness.md).

## 6. Operational checklist

- Pin the release archive and runtime base image (prefer an image digest for production).
- Verify plugin provenance and keep plugin/config directories non-writable by the workload.
- Mount only required state paths as writable; keep the root filesystem read-only where possible.
- Test graceful stop with the actual graph and plugin set before selecting a timeout.
- Confirm restart behavior for success, runtime failure, usage error, and interruption.
- Collect stdout/stderr centrally; export trace/DOT during canaries or incident investigation.
- Treat process liveness and graph readiness as separate signals.
