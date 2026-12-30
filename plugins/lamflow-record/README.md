# lamflow-record

Deterministic multi-port packet recording, offline replay, and golden-output diff harness for LamFlow (Plugin ABI v3 / Core ABI v6).

## Features

- **Compact, self-describing `.lmrec` v1 binary container** (`LMREC01` header + port table + per-record IEEE 802.3 CRC32 framing + `EOS1` trailer).
- **Full packet fidelity**: captures and restores exact monotonic timestamps, sorted typed packet metadata (`i64`, `f64`, `bool`, `str`), all built-in types (`Bytes`, `I64`, `F64`, `Bool`, `Str`, strided/dense `LamFlowBuffer` across all 9 dtypes), and registered custom C++ structs (`type_id >= 16`, verified against `lamflow_type_size` / `lamflow_type_align` / `lamflow_type_id`).
- **`PacketRecorder` (multi-port sink)**: attach via zero-copy fan-out to any 1..N edges in a live graph.
- **`PacketReplayer` (multi-port source)**: replays recordings either at `pace: full_speed` (deterministic CI regression runs) or `pace: realtime` with configurable `speed` multiplier (cooperative `SourceYield` pacing), `port_map: name | index | name_or_index`, and `start_ts` / `end_ts` incident window slicing.
- **`lamflow-record-diff` golden-test harness**: inspects `.lmrec` recordings and compares golden vs actual recordings bit-exactly or with configurable `--float-atol` / `--float-rtol` and `--ignore-metadata-key` filters (JSON output + CI-friendly exit codes `0` match / `1` mismatch / `2` error).

## Build & Test against Installed LamFlow SDK

```bash
cmake -S plugins/lamflow-record -B plugins/lamflow-record/build -DCMAKE_PREFIX_PATH=/path/to/lamflow-sdk
cmake --build plugins/lamflow-record/build --parallel
ctest --test-dir plugins/lamflow-record/build --output-on-failure
```

## CLI Workflow

```bash
# Record live streams
LAMFLOW_KERNEL_PATH=plugins/lamflow-record/build \
  lamflow run plugins/lamflow-record/examples/record_pipeline.yaml \
  -- input_path=input.txt recording_path=session.lmrec

# Inspect recorded session
plugins/lamflow-record/build/lamflow-record-diff inspect session.lmrec --json

# Replay deterministically & compare against golden output
LAMFLOW_KERNEL_PATH=plugins/lamflow-record/build \
  lamflow run plugins/lamflow-record/examples/replay_pipeline.yaml \
  -- recording_path=session.lmrec replayed_recording_path=actual.lmrec output_path=out.txt

plugins/lamflow-record/build/lamflow-record-diff compare session.lmrec actual.lmrec --json
```
