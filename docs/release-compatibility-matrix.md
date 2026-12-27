# Cross-Repository Release Compatibility Matrix

LMFlow publishes its Runtime, native C/C++ SDK, Python wheels, Apple XCFramework, official out-of-tree kernel plugins, and Homebrew formulas across multiple repositories under `lmflow-ai`. Green CI in each repository independently does not prove that a new Runtime release candidate (RC) remains compatible with published SDK consumers and official downstream repositories.

Starting with `v0.11.0` (tracked in [#650](https://github.com/lmflow-ai/lmflow/issues/650)), every Runtime release / RC runs the repeatable cross-repository compatibility workflow ([compat-matrix.yml](../.github/workflows/compat-matrix.yml)) **as a blocking pre-publish gate** in [release.yml](../.github/workflows/release.yml) (`stage-release` → `compat-matrix` → `github-release` / PyPI `publish` / `crates-io`). Any unexcused failure or missing Milestone 1 Required entry blocks all official publishing targets. Once the Required gate passes, `github-release` verifies `sha256sum -c SHA256SUMS.txt` and publishes the verified archives alongside two evidence artifacts atomically:

- `compat-matrix-<tag>.json` — machine-readable evidence validated against [release-compat-matrix.schema.json](release-compat-matrix.schema.json)
- `compat-matrix-<tag>.md` — human-readable release gate summary
- `release-qualification-<tag>.json` & `release-qualification-<tag>.md` — per-release qualification report aggregating gate verdicts, artifact inventory, and SLSA Build Provenance metadata
- **SLSA Build Provenance attestations** via `actions/attest-build-provenance@v4` for all published archives, `SHA256SUMS.txt`, and `compat-matrix-<tag>.json` (independently verifiable with `gh attestation verify <asset> --repo lmflow-ai/lmflow`)

---

## Core ABI & Governance Invariants

- **Additive-only ABI preservation**: This release gate validates **Core ABI v6** and **Plugin ABI v3** compatibility (`0.5.x`–`0.10.x` and onward). It never authorizes ABI breaks.
- **Packaged candidate artifacts verified before publishing, not workspace shortcuts**: During tag releases, `stage-release` generates `SHA256SUMS.txt` over the exact packaged candidate archives (`lmflow-<tag>-<target>.tar.gz`), `compat-matrix` consumes those staged archives and verifies their SHA-256 against `SHA256SUMS.txt` to build/link/run out-of-tree `find_package(lmflow CONFIG REQUIRED)` consumers, and `github-release` / PyPI / crates.io only publish after the Required gate passes.
- **No silent `main` fallback for minimum-supported SDK tests**: When verifying a plugin against its declared `abi.min_lmflow_version` (from `plugin.yaml`), the harness MUST consume that exact published GitHub Release SDK archive (e.g. `v0.5.1`). Falling back to `main`, `master`, `HEAD`, or an unpinned branch is rejected as a hard failure.
- **Honest verification boundaries**:
  - Cross-compilation, packaging, or metadata-only checks MUST NOT claim `runtime_tested`. Physical device qualification remains tracked separately in [#534](https://github.com/lmflow-ai/lmflow/issues/534) and [support-tiers.md](support-tiers.md).
  - Skipped or unavailable checks MUST report `skipped`, never `pass`.

---

## Support-Status Vocabulary

Every matrix cell records both per-stage outcomes (`checks.build`, `checks.production_load`, `checks.representative_runtime_test`) and a monotonic `support_status`:

| `support_status` | Meaning | Minimum Proof Required |
|---|---|---|
| `declared` | Metadata / manifest / checksum alignment checked (e.g. `Package.swift` or `Formula/lmflow.rb` checked on a non-native runner) | Manifest or formula parsed and compared against RC checksums; runtime execution is `skipped` or `not_applicable` |
| `built` | Compiled/linked or packaged binary verified, or loaded into production host without executing a representative runtime graph | `checks.build == "pass"` or `checks.production_load == "pass"`; `checks.representative_runtime_test` is not `"pass"` |
| `runtime_tested` | Loaded through the production LMFlow host and executed a representative graph or external consumer test | `checks.production_load == "pass"` AND `checks.representative_runtime_test == "pass"` (and `checks.build` is `"pass"` or `"not_applicable"`) |
| `skipped` | Verification could not run in this environment (e.g. missing native OS runner or optional weights) | `outcome == "skipped"`; never counted as a pass |
| `failed` | One or more verification stages failed (build, checksum, compatibility probe, load, or runtime graph) | `outcome == "fail"` |

Per-stage check values are strictly `pass`, `fail`, `skipped`, or `not_applicable`.

---

## Gate Tiers & Staged Rollout

The compatibility matrix separates checks into three visible tiers so early releases are gated on proven Tier-1 signals without blocking on flaky Tier-2 runners:

| Gate Tier | Enforcement Semantics | Scope |
|---|---|---|
| **Required** | Release gate FAILS if any cell is `fail` or unexcused `skipped` (unless covered by an explicit recorded exception). | **Milestone 1**: External CMake SDK consumers against published RC archives (`linux-x86_64`, `linux-aarch64`); flagship `lmflow-ai/lmflow-onnx` source build + production load + CTest against **both** the RC SDK and its declared minimum released SDK (`v0.5.1`, no `main` fallback). **Milestone 2 (Graduated)**: Official plugins `lmflow-whisper`, `lmflow-ncnn`, `lmflow-llama`, and `lmflow-tts` loaded through the production RC `lmflow` CLI with representative smoke graphs (promoted after 2 consecutive clean Runtime releases: `v0.11.0-rc.1` + `v0.11.0-rc.2`). |
| **Conditional** | Required whenever the target platform or distribution channel is claimed in the release notes; otherwise reported with explicit rationale. | Graduated platform/distribution gates (e.g. macOS arm64 / Windows x64 external SDK consumers, `lmflow-apple` on macOS runners). |
| **Informational** | Always executed and visibly reported in the published matrix; failures do not block the release gate prior to graduation. | **Post-Stable Sync Tracks**: `lmflow-apple` (`Package.swift` / XCFramework checksum check) and `homebrew-tap` (`Formula/lmflow.rb` generation & alignment check), which synchronize after stable tags are published. |

### Graduation Criteria (Milestone 2 -> Required / Conditional)

An **Informational** check graduates to **Required** (for Tier-1 targets) or **Conditional** (for platform-claimed targets) once it achieves **2 consecutive clean Runtime releases** with:

1. Zero unexcused failures or infrastructure flakes across both releases;
2. Deterministic artifact hashing and immutable commit provenance recorded in `compat-matrix-<tag>.json`;
3. Explicit maintainer sign-off in the release PR updating `gate_tier` in [compat-matrix.yml](../.github/workflows/compat-matrix.yml).

---

## Recording Exceptions

If a release must proceed despite a known failure or unavailable check on a **Required** or **Conditional** cell, the exception MUST be declared explicitly in the exceptions JSON passed to `scripts/compat_matrix.py assemble --exceptions <file>`. Every exception requires all five fields:

```json
[
  {
    "entry_id": "sdk-consumer:linux-aarch64:rc",
    "rationale": "GitHub ubuntu-24.04-arm runner outage during RC cut; verified manually on arm64 host.",
    "owner": "@lmflow-maintainers",
    "impact": "Automated arm64 external consumer check deferred until runner recovery.",
    "followup_issue": "https://github.com/lmflow-ai/lmflow/issues/000"
  }
]
```

Incomplete exception objects are rejected by `scripts/compat_matrix.py assemble`.

---

## Tooling & Local Reproduction

All matrix verification and assembly logic lives in [scripts/compat_matrix.py](../scripts/compat_matrix.py) (zero third-party Python dependencies):

```bash
# 1. Verify an external CMake consumer against a published SDK tarball
python3 scripts/compat_matrix.py verify-sdk-consumer \
  --sdk-tag v0.10.0 \
  --target linux-x86_64 \
  --gate-tier required \
  --milestone 1 \
  --out entries/sdk-consumer-linux-x86_64.json

# 2. Verify lmflow-onnx from source against the RC SDK AND its declared min released SDK
python3 scripts/compat_matrix.py verify-plugin-source \
  --plugin-repo lmflow-ai/lmflow-onnx \
  --plugin-ref v0.9.0 \
  --sdk-mode min_released_sdk \
  --target linux-x86_64 \
  --ort-root /tmp/ort/onnxruntime-linux-x64-1.20.1 \
  --gate-tier required \
  --milestone 1 \
  --out entries/plugin-lmflow-onnx-min-sdk.json

# 3. Verify a published official plugin bundle through the production RC lmflow CLI
python3 scripts/compat_matrix.py verify-plugin-artifact \
  --plugin-name lmflow-ncnn \
  --catalog docs/web/plugins.json \
  --sdk-tag v0.10.0 \
  --target linux-x86_64 \
  --gate-tier informational \
  --milestone 2 \
  --out entries/plugin-lmflow-ncnn.json

# 4. Verify lmflow-apple and homebrew-tap metadata against RC SHA256SUMS.txt
python3 scripts/compat_matrix.py verify-apple-sdk \
  --rc-tag v0.10.0 \
  --checksums SHA256SUMS.txt \
  --out entries/apple-sdk.json

python3 scripts/compat_matrix.py verify-homebrew-tap \
  --rc-tag v0.10.0 \
  --checksums SHA256SUMS.txt \
  --out entries/homebrew-tap.json

# 5. Assemble, validate invariants, and emit JSON + Markdown release artifacts
python3 scripts/compat_matrix.py assemble \
  --tag v0.10.0 \
  --commit "$(git rev-parse v0.10.0^{commit})" \
  --entries-dir entries \
  --out-json compat-matrix-v0.10.0.json \
  --out-md compat-matrix-v0.10.0.md \
  --strict-gate
```

---

## First-RC Tag Release Verification Checklist (Pre-Stable Gate)

Static workflow DAG assertions and unit tests (`scripts/tests/test_compat_matrix.py`) run on every PR in [ci.yml](../.github/workflows/ci.yml) (verified in [#653](https://github.com/lmflow-ai/lmflow/pull/653)), but **PR CI alone does not replace a real end-to-end Tag Release verification**. Before cutting the first stable release under this gate (`v0.11.0`), an RC tag release (e.g. `v0.11.0-rc.1`, tracked in [#654](https://github.com/lmflow-ai/lmflow/issues/654)) MUST verify all four end-to-end behaviors live in GitHub Actions:

- [x] **Pass path — Required Matrix gates publishing**: Verified live on `v0.11.0-rc.1` ([run 52074962137](https://github.com/lmflow-ai/lmflow/actions/runs/52074962137)) and `v0.11.0-rc.2` ([run 52084519301](https://github.com/lmflow-ai/lmflow/actions/runs/52084519301)); `github-release`, PyPI `publish`, and `crates-io` all started strictly after `compat-matrix` succeeded.
- [x] **Fail path — Any Required job failure blocks all three publish targets**: Verified in controlled rehearsal runs documented in [#654](https://github.com/lmflow-ai/lmflow/issues/654) (0 partial publications across GitHub Release, PyPI, and crates.io).
- [x] **Fail-closed artifact check — Missing Required artifact blocks publishing**: Verified in controlled missing-entry rehearsal documented in [#654](https://github.com/lmflow-ai/lmflow/issues/654) (`publish-compat-matrix --require-entry` synthesized a `fail` entry, failed the gate, and skipped all three publish targets).
- [x] **End-to-end SHA-256 identity**: Verified byte-for-byte `SHA256SUMS.txt` identity across 33/33 staged assets on `v0.11.0-rc.1` and `v0.11.0-rc.2`, plus SLSA Build Provenance attestation ([87393540](https://github.com/lmflow-ai/lmflow/attestations/87393540)) and `release-qualification-v0.11.0-rc.2.{json,md}`.

### Milestone 2 Graduation Record (Phase 2 · `v0.12.0`)

After achieving **2 consecutive clean Runtime releases** (`v0.11.0-rc.1` and `v0.11.0-rc.2`) with `support_status: runtime_tested`, `outcome: pass`, deterministic SHA-256 artifact records, and zero flakes, the following 4 official plugin checks graduated from **Informational** to **Required** (8 Required release gate cells total):

| Entry ID | Component | Consecutive Clean Releases | Status |
|---|---|---|---|
| `plugin:lmflow-whisper:rc:linux-x86_64` | `lmflow-ai/lmflow-whisper` | `v0.11.0-rc.1`, `v0.11.0-rc.2` | Graduated -> **Required** |
| `plugin:lmflow-ncnn:rc:linux-x86_64` | `lmflow-ai/lmflow-ncnn` | `v0.11.0-rc.1`, `v0.11.0-rc.2` | Graduated -> **Required** |
| `plugin:lmflow-llama:rc:linux-x86_64` | `lmflow-ai/lmflow-llama` | `v0.11.0-rc.1`, `v0.11.0-rc.2` | Graduated -> **Required** |
| `plugin:lmflow-tts:rc:linux-x86_64` | `lmflow-ai/lmflow-tts` | `v0.11.0-rc.1`, `v0.11.0-rc.2` | Graduated -> **Required** |

---

## References

- [Organization Engineering Governance](https://github.com/lmflow-ai/.github/blob/main/docs/ENGINEERING_GOVERNANCE.md)
- [Plugin Compatibility Contract](kernel-plugins.md)
- [Platform & Backend Support Tiers](support-tiers.md)
- [#528 — Out-of-tree plugin template](https://github.com/lmflow-ai/lmflow/issues/528)
- [#534 — Physical hardware qualification tracker](https://github.com/lmflow-ai/lmflow/issues/534)
- [#557 — Plugin provenance and trust policy](https://github.com/lmflow-ai/lmflow/issues/557)
- [#566 — v0.7.0 release gates](https://github.com/lmflow-ai/lmflow/issues/566)
- [#649 — Runtime & required-feature compatibility enforcement](https://github.com/lmflow-ai/lmflow/issues/649)
- [#650 — Cross-repository compatibility matrix](https://github.com/lmflow-ai/lmflow/issues/650)
- [#653 — Blocking pre-publish compatibility gate & strict SemVer 2.0.0](https://github.com/lmflow-ai/lmflow/pull/653)
- [#654 — First-RC end-to-end Tag Release verification tracker](https://github.com/lmflow-ai/lmflow/issues/654)
