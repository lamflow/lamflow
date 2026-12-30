#!/bin/sh
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)

require_text() {
    file=$1
    text=$2
    if ! grep -Fq "$text" "$file"; then
        echo "missing expected text in $file: $text" >&2
        exit 1
    fi
}

require_text "$HERE/Dockerfile" "FROM ubuntu:24.04"
require_text "$HERE/Dockerfile" "COPY --chown=0:0 dist/lamflow /usr/local/bin/lamflow"
require_text "$HERE/Dockerfile" "COPY --chown=0:0 dist/kernels/ /usr/local/bin/kernels/"
require_text "$HERE/Dockerfile" "STOPSIGNAL SIGTERM"
require_text "$HERE/Dockerfile" "USER 10001:10001"
require_text "$HERE/Dockerfile" 'ENTRYPOINT ["/usr/local/bin/lamflow"]'
require_text "$HERE/systemd/lamflow.service" "KillSignal=SIGTERM"
require_text "$HERE/systemd/lamflow.service" "TimeoutStopSec=30s"
require_text "$HERE/systemd/lamflow.service" "Restart=on-failure"
require_text "$HERE/systemd/lamflow.service" "RestartPreventExitStatus=2 130"
require_text "$HERE/systemd/lamflow.service" "ProtectSystem=strict"
require_text "$HERE/systemd/lamflow.service" "ReadOnlyPaths=/etc/lamflow"
require_text "$HERE/systemd/lamflow.service" "ReadWritePaths=/var/lib/lamflow"
require_text "$HERE/examples/graph.yaml" "kernel: FileSource"
require_text "$HERE/examples/graph.yaml" "kernel: FileSink"
test -d "$HERE/dist/kernels"
test -f "$HERE/.dockerignore"

sh -n "$HERE/scripts/validate.sh"

if [ -n "${LAMFLOW_BIN:-}" ]; then
    "$LAMFLOW_BIN" check-config "$HERE/examples/graph.yaml" --json >/dev/null
    SMOKE_DIR=$(mktemp -d "${TMPDIR:-/tmp}/lamflow-deploy-smoke.XXXXXX")
    trap 'rm -rf "$SMOKE_DIR"' EXIT
    cp "$HERE/examples/input.txt" "$SMOKE_DIR/input.txt"
    sed "s|/var/lib/lamflow|$SMOKE_DIR|g" "$HERE/examples/graph.yaml" > "$SMOKE_DIR/graph.yaml"
    "$LAMFLOW_BIN" run "$SMOKE_DIR/graph.yaml" --metrics-out "$SMOKE_DIR/metrics.prom" --json >/dev/null
    cmp -s "$HERE/examples/input.txt" "$SMOKE_DIR/output.txt"
    require_text "$SMOKE_DIR/metrics.prom" "lamflow_graph_run_status{"
    echo "single-host deployment reference: static + CLI smoke checks passed"
else
    echo "single-host deployment reference: static checks passed"
fi
