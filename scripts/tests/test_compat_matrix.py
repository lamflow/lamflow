#!/usr/bin/env python3
"""Unit tests for scripts/compat_matrix.py (Issue #650 release compatibility matrix)."""

from __future__ import annotations

import hashlib
import json
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPTS_DIR = Path(__file__).resolve().parent.parent
REPO_ROOT = SCRIPTS_DIR.parent
if str(SCRIPTS_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPTS_DIR))

import compat_matrix as cm  # noqa: E402


FAKE_COMMIT = "a" * 40
FAKE_SHA = "b" * 64


def make_entry(**overrides):
    base = {
        "id": "sdk-consumer:linux-x86_64:rc",
        "component": "lmflow-ai/lmflow",
        "kind": "sdk_consumer",
        "gate_tier": "required",
        "milestone": 1,
        "sdk_mode": "rc_artifact",
        "sdk_version": "v0.11.0-rc.1",
        "sdk_artifact": "lmflow-v0.11.0-rc.1-linux-x86_64.tar.gz",
        "sdk_artifact_sha256": FAKE_SHA,
        "component_ref": "v0.11.0-rc.1",
        "component_commit": FAKE_COMMIT,
        "declared_min_lmflow_version": None,
        "declared_required_features": [],
        "platform": {
            "target": "linux-x86_64",
            "os": "linux",
            "arch": "x86_64",
            "toolchain": "cmake:3.30; c++:g++ 13; python:3.11",
        },
        "support_status": "runtime_tested",
        "checks": {
            "build": "pass",
            "production_load": "pass",
            "representative_runtime_test": "pass",
        },
        "outcome": "pass",
        "artifacts": [
            {
                "name": "lmflow-v0.11.0-rc.1-linux-x86_64.tar.gz",
                "sha256": FAKE_SHA,
                "size_bytes": 123456,
            }
        ],
        "ci_run_url": "https://github.com/lmflow-ai/lmflow/actions/runs/12345",
        "notes": "ok",
    }
    base.update(overrides)
    return base


class TestCompatMatrixParsers(unittest.TestCase):
    def test_parse_plugin_yaml_official_format(self) -> None:
        raw = """schema_version: 1
name: lmflow-onnx
version: 0.9.0
repository: https://github.com/lmflow-ai/lmflow-onnx
abi:
  core_abi_version: 6
  plugin_abi_version: 3
  min_lmflow_version: "0.5.1"
  required_features:
    - plugin_compat_v1
  optional_features: [gpu_buffer]
kernels:
  - name: OnnxInfer
    summary: Tensor inference
    inputs:
      - name: tensor
        type: Buffer
    outputs:
      - name: logits
        type: Buffer
  - name: OnnxDetect
    summary: Object detection
"""
        parsed = cm.parse_plugin_yaml(raw)
        self.assertEqual(parsed["schema_version"], 1)
        self.assertEqual(parsed["name"], "lmflow-onnx")
        self.assertEqual(parsed["version"], "0.9.0")
        self.assertEqual(parsed["abi"]["core_abi_version"], 6)
        self.assertEqual(parsed["abi"]["plugin_abi_version"], 3)
        self.assertEqual(parsed["abi"]["min_lmflow_version"], "0.5.1")
        self.assertEqual(parsed["abi"]["required_features"], ["plugin_compat_v1"])
        self.assertEqual(parsed["abi"]["optional_features"], ["gpu_buffer"])
        self.assertEqual(parsed["kernels"], ["OnnxInfer", "OnnxDetect"])

    def test_forbid_main_fallback_in_min_released_sdk(self) -> None:
        for bad in ("main", "master", "HEAD", "auto", "latest", "0.5.1", "feature/foo"):
            with self.assertRaises(ValueError, msg=f"should reject {bad!r}"):
                cm.validate_released_sdk_tag(bad, sdk_mode="min_released_sdk")
        self.assertEqual(cm.validate_released_sdk_tag("v0.5.1", sdk_mode="min_released_sdk"), "v0.5.1")
        self.assertEqual(cm.validate_released_sdk_tag("v0.11.0-rc.1", sdk_mode="rc_artifact"), "v0.11.0-rc.1")

    def test_parse_apple_package_swift_and_homebrew_formula(self) -> None:
        pkg = """
        .binaryTarget(
            name: "CLmFlow",
            url: "https://github.com/lmflow-ai/lmflow/releases/download/v0.10.0/CLmFlow-v0.10.0.xcframework.zip",
            checksum: "c577ea9e4adaf4f01826ab37b114c96f37a9b5b6871834b6a25e4267166d171a"
        )
        """
        url, sha = cm.parse_apple_package_swift(pkg)
        self.assertTrue(url.endswith("CLmFlow-v0.10.0.xcframework.zip"))
        self.assertEqual(sha, "c577ea9e4adaf4f01826ab37b114c96f37a9b5b6871834b6a25e4267166d171a")

        rb = """
class Lmflow < Formula
  version "0.10.0"
  on_macos do
    on_arm do
      url "https://github.com/lmflow-ai/lmflow/releases/download/v0.10.0/lmflow-v0.10.0-macos-arm64.tar.gz"
      sha256 "0723a7e6a1490146afdb141ecadca5ef5ae768ad684175dc5029d902d37cfdb9"
    end
  end
end
"""
        parsed_rb = cm.parse_homebrew_formula(rb)
        self.assertEqual(parsed_rb["version"], "0.10.0")
        self.assertEqual(
            parsed_rb["assets"]["lmflow-v0.10.0-macos-arm64.tar.gz"],
            "0723a7e6a1490146afdb141ecadca5ef5ae768ad684175dc5029d902d37cfdb9",
        )


class TestCompatMatrixInvariants(unittest.TestCase):
    def test_validate_entry_rejects_main_in_min_released_sdk(self) -> None:
        bad = make_entry(
            id="plugin:lmflow-onnx:min-sdk:linux-x86_64",
            kind="official_plugin",
            sdk_mode="min_released_sdk",
            sdk_version="main",
        )
        errs = cm.validate_entry(bad)
        self.assertTrue(any("silent main/branch fallback forbidden" in e for e in errs))

    def test_validate_entry_rejects_runtime_tested_without_runtime_pass(self) -> None:
        bad = make_entry(
            support_status="runtime_tested",
            checks={
                "build": "pass",
                "production_load": "pass",
                "representative_runtime_test": "skipped",
            },
        )
        errs = cm.validate_entry(bad)
        self.assertTrue(any("support_status=runtime_tested requires" in e for e in errs))

    def test_validate_entry_rejects_skipped_reported_as_pass(self) -> None:
        bad = make_entry(
            support_status="built",
            checks={
                "build": "skipped",
                "production_load": "skipped",
                "representative_runtime_test": "skipped",
            },
            outcome="pass",
        )
        errs = cm.validate_entry(bad)
        self.assertTrue(any("outcome must be skipped, never pass" in e for e in errs))

    def test_assemble_distinguishes_required_vs_informational_and_exceptions(self) -> None:
        req_ok = make_entry(id="sdk-consumer:linux-x86_64:rc", gate_tier="required", outcome="pass")
        info_fail = make_entry(
            id="plugin:lmflow-tts:rc:linux-x86_64",
            component="lmflow-ai/lmflow-tts",
            kind="official_plugin",
            gate_tier="informational",
            milestone=2,
            support_status="failed",
            checks={"build": "not_applicable", "production_load": "fail", "representative_runtime_test": "skipped"},
            outcome="fail",
        )
        report = cm.assemble_matrix(
            tag="v0.11.0-rc.1",
            runtime_version="0.11.0-rc.1",
            source_commit=FAKE_COMMIT,
            entries=[req_ok, info_fail],
            ci_run_url="https://github.com/lmflow-ai/lmflow/actions/runs/999",
        )
        self.assertEqual(report["summary"]["overall_gate_status"], "pass")
        self.assertEqual(report["summary"]["required"]["passed"], 1)
        self.assertEqual(report["summary"]["informational"]["failed"], 1)

        md = cm.render_markdown(report)
        self.assertIn("Required Gates (Milestone 1)", md)
        self.assertIn("Informational Checks (Milestone 2", md)
        self.assertIn("2 consecutive clean Runtime releases", md)

        # Now test an unexcused Required skip -> overall gate MUST fail
        req_skip = make_entry(
            id="sdk-consumer:linux-aarch64:rc",
            gate_tier="required",
            support_status="skipped",
            checks={"build": "skipped", "production_load": "skipped", "representative_runtime_test": "skipped"},
            outcome="skipped",
        )
        report_fail = cm.assemble_matrix(
            tag="v0.11.0-rc.1",
            runtime_version="0.11.0-rc.1",
            source_commit=FAKE_COMMIT,
            entries=[req_ok, req_skip],
        )
        self.assertEqual(report_fail["summary"]["overall_gate_status"], "fail")

        # Incomplete exception must be rejected
        with self.assertRaises(ValueError):
            cm.assemble_matrix(
                tag="v0.11.0-rc.1",
                runtime_version="0.11.0-rc.1",
                source_commit=FAKE_COMMIT,
                entries=[req_ok, req_skip],
                exceptions=[{"entry_id": "sdk-consumer:linux-aarch64:rc", "rationale": "outage", "owner": "", "impact": "none", "followup_issue": "#1"}],
            )

        # Complete exception allows gate to pass while visibly recording excused count
        report_excused = cm.assemble_matrix(
            tag="v0.11.0-rc.1",
            runtime_version="0.11.0-rc.1",
            source_commit=FAKE_COMMIT,
            entries=[req_ok, req_skip],
            exceptions=[
                {
                    "entry_id": "sdk-consumer:linux-aarch64:rc",
                    "rationale": "arm64 runner outage; verified manually on Graviton host",
                    "owner": "@lmflow-maintainers",
                    "impact": "automated arm64 check skipped for RC1 only",
                    "followup_issue": "https://github.com/lmflow-ai/lmflow/issues/650",
                }
            ],
        )
        self.assertEqual(report_excused["summary"]["overall_gate_status"], "pass")
        self.assertEqual(report_excused["summary"]["required"]["excused"], 1)
        self.assertIn("(excused)", cm.render_markdown(report_excused))

    def test_offline_apple_and_homebrew_verifiers(self) -> None:
        mac_sha = hashlib.sha256(b"mac").hexdigest()
        x64_sha = hashlib.sha256(b"x64").hexdigest()
        arm_sha = hashlib.sha256(b"arm").hexdigest()
        xc_sha = hashlib.sha256(b"xc").hexdigest()

        with tempfile.TemporaryDirectory(prefix="lmflow-compat-test-") as td:
            root = Path(td)
            sums = root / "SHA256SUMS.txt"
            sums.write_text(
                f"{mac_sha}  lmflow-v0.10.0-macos-arm64.tar.gz\n"
                f"{x64_sha}  lmflow-v0.10.0-linux-x86_64.tar.gz\n"
                f"{arm_sha}  lmflow-v0.10.0-linux-aarch64.tar.gz\n"
                f"{xc_sha}  CLmFlow-v0.10.0.xcframework.zip\n",
                encoding="utf-8",
            )

            apple_dir = root / "lmflow-apple"
            apple_dir.mkdir()
            (apple_dir / "Package.swift").write_text(
                f"""
let package = Package(
  targets: [
    .binaryTarget(
      name: "CLmFlow",
      url: "https://github.com/lmflow-ai/lmflow/releases/download/v0.10.0/CLmFlow-v0.10.0.xcframework.zip",
      checksum: "{xc_sha}"
    )
  ]
)
""",
                encoding="utf-8",
            )
            apple_out = root / "apple.json"
            rc = cm.main([
                "verify-apple-sdk",
                "--rc-tag", "v0.10.0",
                "--checksums", str(sums),
                "--repo-dir", str(apple_dir),
                "--out", str(apple_out),
            ])
            self.assertEqual(rc, 0)
            apple_entry = json.loads(apple_out.read_text(encoding="utf-8"))
            self.assertEqual(apple_entry["outcome"], "pass")
            self.assertEqual(apple_entry["support_status"], "declared")
            self.assertEqual(apple_entry["checks"]["representative_runtime_test"], "skipped")
            self.assertEqual(cm.validate_entry(apple_entry), [])

            tap_dir = root / "homebrew-tap"
            (tap_dir / "Formula").mkdir(parents=True)
            # Generate matching formula into tap_dir first
            cm.run_cmd(
                [
                    sys.executable,
                    str(REPO_ROOT / "scripts" / "generate_homebrew_formula.py"),
                    "--version", "v0.10.0",
                    "--checksums", str(sums),
                    "--out", str(tap_dir / "Formula" / "lmflow.rb"),
                ],
                check=True,
            )
            brew_out = root / "homebrew.json"
            rc2 = cm.main([
                "verify-homebrew-tap",
                "--rc-tag", "v0.10.0",
                "--checksums", str(sums),
                "--generator-script", str(REPO_ROOT / "scripts" / "generate_homebrew_formula.py"),
                "--tap-dir", str(tap_dir),
                "--out", str(brew_out),
            ])
            self.assertEqual(rc2, 0)
            brew_entry = json.loads(brew_out.read_text(encoding="utf-8"))
            self.assertEqual(brew_entry["outcome"], "pass")
            self.assertEqual(brew_entry["support_status"], "declared")
            self.assertEqual(cm.validate_entry(brew_entry), [])

    def test_schema_json_is_valid_json(self) -> None:
        schema_path = REPO_ROOT / "docs" / "release-compat-matrix.schema.json"
        schema = json.loads(schema_path.read_text(encoding="utf-8"))
        self.assertEqual(schema["properties"]["schema_version"]["const"], 1)
        self.assertIn("matrixEntry", schema["$defs"])
        self.assertIn("gateException", schema["$defs"])


if __name__ == "__main__":
    unittest.main()
