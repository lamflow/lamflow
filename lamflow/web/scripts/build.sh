#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$SCRIPT_DIR"

WASM_TARGET="wasm32-unknown-unknown"
WASM_BIN="target/${WASM_TARGET}/release/lamflow_web.wasm"
OUT_WEB="dist/pkg-web"
OUT_NODE="dist/pkg-node"

find_tool() {
  local name="$1"
  local cache_pattern="$2"
  if command -v "$name" >/dev/null 2>&1; then
    command -v "$name"
    return 0
  fi
  local found
  found="$(find "${HOME}/.cache/.wasm-pack" -type f -name "$cache_pattern" 2>/dev/null | head -n 1 || true)"
  if [[ -n "$found" ]]; then
    echo "$found"
    return 0
  fi
  return 1
}

WASM_BINDGEN="$(find_tool wasm-bindgen wasm-bindgen || true)"
if [[ -z "$WASM_BINDGEN" ]]; then
  echo "error: wasm-bindgen CLI not found (install via 'cargo install wasm-bindgen-cli' or run wasm-pack once)" >&2
  exit 1
fi

WASM_OPT="$(find_tool wasm-opt wasm-opt || true)"

echo "[lamflow-web] Building release wasm32 binary..."
CARGO_EXTRA_FLAGS=()
if [[ "${LAMFLOW_WEB_OFFLINE:-0}" == "1" ]]; then
  CARGO_EXTRA_FLAGS+=(--offline)
fi
cargo build --release --target "$WASM_TARGET" "${CARGO_EXTRA_FLAGS[@]}"

mkdir -p "$OUT_WEB" "$OUT_NODE"

echo "[lamflow-web] Generating ESM web bindings -> $OUT_WEB"
"$WASM_BINDGEN" --target web --out-dir "$OUT_WEB" --out-name lamflow_web "$WASM_BIN"

echo "[lamflow-web] Generating Node.js bindings -> $OUT_NODE"
"$WASM_BINDGEN" --target nodejs --out-dir "$OUT_NODE" --out-name lamflow_web "$WASM_BIN"

if [[ -n "$WASM_OPT" && "${LAMFLOW_WEB_SKIP_OPT:-0}" != "1" ]]; then
  echo "[lamflow-web] Running wasm-opt -Oz..."
  "$WASM_OPT" -Oz --enable-bulk-memory --enable-nontrapping-float-to-int --enable-sign-ext --enable-mutable-globals "$OUT_WEB/lamflow_web_bg.wasm" -o "$OUT_WEB/lamflow_web_bg.wasm"
  cp "$OUT_WEB/lamflow_web_bg.wasm" "$OUT_NODE/lamflow_web_bg.wasm"
fi

RAW_SIZE="$(wc -c < "$OUT_WEB/lamflow_web_bg.wasm")"
GZIP_SIZE="$(gzip -c "$OUT_WEB/lamflow_web_bg.wasm" | wc -c)"
echo "[lamflow-web] Built $OUT_WEB/lamflow_web_bg.wasm: ${RAW_SIZE} bytes raw, ${GZIP_SIZE} bytes gzipped"
