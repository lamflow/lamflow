#!/usr/bin/env python3
"""Unit tests for scripts/compat_matrix.py (Issue #650 release compatibility matrix)."""

from __future__ import annotations

import hashlib
import http.client
import io
import json
import subprocess
import sys
import tempfile
import unittest
import urllib.error
from pathlib import Path
from unittest import mock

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
        "component": "lamflow/lamflow",
        "kind": "sdk_consumer",
        "gate_tier": "required",
        "milestone": 1,
        "sdk_mode": "rc_artifact",
        "sdk_version": "v0.11.0-rc.1",
        "sdk_artifact": "lamflow-v0.11.0-rc.1-linux-x86_64.tar.gz",
        "sdk_artifact_sha256": FAKE_SHA,
        "component_ref": "v0.11.0-rc.1",
        "component_commit": FAKE_COMMIT,
        "declared_min_lamflow_version": None,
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
                "name": "lamflow-v0.11.0-rc.1-linux-x86_64.tar.gz",
                "sha256": FAKE_SHA,
                "size_bytes": 123456,
            }
        ],
        "ci_run_url": "https://github.com/lamflow/lamflow/actions/runs/12345",
        "notes": "ok",
    }
    base.update(overrides)
    return base


class TestCompatMatrixParsers(unittest.TestCase):
    def test_parse_plugin_yaml_official_format(self) -> None:
        raw = """schema_version: 1
name: lamflow-onnx
version: 0.9.0
repository: https://github.com/lamflow/lamflow-onnx
abi:
  core_abi_version: 6
  plugin_abi_version: 3
  min_lamflow_version: "0.5.1"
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
        self.assertEqual(parsed["name"], "lamflow-onnx")
        self.assertEqual(parsed["version"], "0.9.0")
        self.assertEqual(parsed["abi"]["core_abi_version"], 6)
        self.assertEqual(parsed["abi"]["plugin_abi_version"], 3)
        self.assertEqual(parsed["abi"]["min_lamflow_version"], "0.5.1")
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
            name: "CLamFlow",
            url: "https://github.com/lamflow/lamflow/releases/download/v0.10.0/CLamFlow-v0.10.0.xcframework.zip",
            checksum: "c577ea9e4adaf4f01826ab37b114c96f37a9b5b6871834b6a25e4267166d171a"
        )
        """
        url, sha = cm.parse_apple_package_swift(pkg)
        self.assertTrue(url.endswith("CLamFlow-v0.10.0.xcframework.zip"))
        self.assertEqual(sha, "c577ea9e4adaf4f01826ab37b114c96f37a9b5b6871834b6a25e4267166d171a")

        rb = """
class Lamflow < Formula
  version "0.10.0"
  on_macos do
    on_arm do
      url "https://github.com/lamflow/lamflow/releases/download/v0.10.0/lamflow-v0.10.0-macos-arm64.tar.gz"
      sha256 "0723a7e6a1490146afdb141ecadca5ef5ae768ad684175dc5029d902d37cfdb9"
    end
  end
end
"""
        parsed_rb = cm.parse_homebrew_formula(rb)
        self.assertEqual(parsed_rb["version"], "0.10.0")
        self.assertEqual(
            parsed_rb["assets"]["lamflow-v0.10.0-macos-arm64.tar.gz"],
            "0723a7e6a1490146afdb141ecadca5ef5ae768ad684175dc5029d902d37cfdb9",
        )


class TestCompatMatrixInvariants(unittest.TestCase):
    def test_validate_entry_rejects_main_in_min_released_sdk(self) -> None:
        bad = make_entry(
            id="plugin:lamflow-onnx:min-sdk:linux-x86_64",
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
            id="plugin:lamflow-tts:rc:linux-x86_64",
            component="lamflow/lamflow-tts",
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
            ci_run_url="https://github.com/lamflow/lamflow/actions/runs/999",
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
                    "owner": "@lamflow-maintainers",
                    "impact": "automated arm64 check skipped for RC1 only",
                    "followup_issue": "https://github.com/lamflow/lamflow/issues/650",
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

        with tempfile.TemporaryDirectory(prefix="lamflow-compat-test-") as td:
            root = Path(td)
            sums = root / "SHA256SUMS.txt"
            sums.write_text(
                f"{mac_sha}  lamflow-v0.10.0-macos-arm64.tar.gz\n"
                f"{x64_sha}  lamflow-v0.10.0-linux-x86_64.tar.gz\n"
                f"{arm_sha}  lamflow-v0.10.0-linux-aarch64.tar.gz\n"
                f"{xc_sha}  CLamFlow-v0.10.0.xcframework.zip\n",
                encoding="utf-8",
            )

            apple_dir = root / "lamflow-apple"
            apple_dir.mkdir()
            (apple_dir / "Package.swift").write_text(
                f"""
let package = Package(
  targets: [
    .binaryTarget(
      name: "CLamFlow",
      url: "https://github.com/lamflow/lamflow/releases/download/v0.10.0/CLamFlow-v0.10.0.xcframework.zip",
      checksum: "{xc_sha}"
    )
  ]
)
""",
                encoding="utf-8",
            )
            sizes = root / "ASSET_SIZES.json"
            sizes.write_text(
                json.dumps({
                    "CLamFlow-v0.10.0.xcframework.zip": 123456,
                    "lamflow-v0.10.0-macos-arm64.tar.gz": 234567,
                    "lamflow-v0.10.0-linux-x86_64.tar.gz": 345678,
                    "lamflow-v0.10.0-linux-aarch64.tar.gz": 456789,
                }),
                encoding="utf-8",
            )
            apple_out = root / "apple.json"
            rc = cm.main([
                "verify-apple-sdk",
                "--rc-tag", "v0.10.0",
                "--checksums", str(sums),
                "--asset-sizes", str(sizes),
                "--repo-dir", str(apple_dir),
                "--out", str(apple_out),
            ])
            self.assertEqual(rc, 0)
            apple_entry = json.loads(apple_out.read_text(encoding="utf-8"))
            self.assertEqual(apple_entry["outcome"], "pass")
            self.assertEqual(apple_entry["support_status"], "declared")
            self.assertEqual(apple_entry["checks"]["representative_runtime_test"], "skipped")
            self.assertEqual(apple_entry["artifacts"][0]["size_bytes"], 123456)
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
                    "--out", str(tap_dir / "Formula" / "lamflow.rb"),
                ],
                check=True,
            )
            brew_out = root / "homebrew.json"
            rc2 = cm.main([
                "verify-homebrew-tap",
                "--rc-tag", "v0.10.0",
                "--checksums", str(sums),
                "--asset-sizes", str(sizes),
                "--generator-script", str(REPO_ROOT / "scripts" / "generate_homebrew_formula.py"),
                "--tap-dir", str(tap_dir),
                "--out", str(brew_out),
            ])
            self.assertEqual(rc2, 0)
            brew_entry = json.loads(brew_out.read_text(encoding="utf-8"))
            self.assertEqual(brew_entry["outcome"], "pass")
            self.assertEqual(brew_entry["support_status"], "declared")
            sizes_by_name = {a["name"]: a["size_bytes"] for a in brew_entry["artifacts"]}
            self.assertEqual(sizes_by_name["lamflow-v0.10.0-macos-arm64.tar.gz"], 234567)
            self.assertEqual(sizes_by_name["lamflow-v0.10.0-linux-x86_64.tar.gz"], 345678)
            self.assertEqual(sizes_by_name["lamflow-v0.10.0-linux-aarch64.tar.gz"], 456789)
            self.assertEqual(cm.validate_entry(brew_entry), [])

    def test_strict_semver_2_0_0_across_python_and_schemas(self) -> None:
        import re

        valid_versions = [
            "0.0.0",
            "0.5.1",
            "0.10.0",
            "1.0.0-alpha",
            "1.0.0-alpha.1",
            "1.0.0-0.3.7",
            "1.0.0-x.7.z.92",
            "1.0.0-01a",
            "1.0.0-alpha+001",
            "1.0.0+20130313144700",
            "1.0.0-beta+exp.sha.5114f85",
            "1.0.0+21AF26D3----117B344092BD",
        ]
        invalid_versions = [
            "",
            " 0.10.0",
            "0.10.0 ",
            "v0.10.0",
            "V0.10.0",
            "+1.0.0",
            "0.10",
            "0.10.0.1",
            "01.2.3",
            "1.02.3",
            "1.2.03",
            "00.0.0",
            "1.0.0-",
            "1.0.0-01",
            "1.0.0-00",
            "1.0.0-alpha.01",
            "1.0.0-alpha..1",
            "1.0.0-.alpha",
            "1.0.0-alpha.",
            "1.0.0+",
            "1.0.0+a..b",
            "1.0.0+.1",
            "1.0.0+1.",
            "1.0.0+a+b",
            "1.0.0+bad_char",
        ]

        plugin_schema = json.loads((REPO_ROOT / "docs" / "plugin-manifest.schema.json").read_text(encoding="utf-8"))
        matrix_schema = json.loads((REPO_ROOT / "docs" / "release-compat-matrix.schema.json").read_text(encoding="utf-8"))
        schema_semver_patterns = [
            plugin_schema["properties"]["version"]["pattern"],
            plugin_schema["properties"]["abi"]["properties"]["min_lamflow_version"]["pattern"],
            plugin_schema["properties"]["abi"]["properties"]["min_runtime_version"]["pattern"],
            matrix_schema["properties"]["release_candidate"]["properties"]["runtime_version"]["pattern"],
            matrix_schema["$defs"]["matrixEntry"]["properties"]["declared_min_lamflow_version"]["pattern"],
        ]
        tag_schema_re = re.compile(matrix_schema["properties"]["release_candidate"]["properties"]["tag"]["pattern"])
        sdk_ver_schema_re = re.compile(matrix_schema["$defs"]["matrixEntry"]["properties"]["sdk_version"]["pattern"])

        for v in valid_versions:
            self.assertTrue(cm.is_strict_semver(v), f"expected valid SemVer 2.0.0: {v!r}")
            self.assertTrue(cm.is_strict_semver_tag(f"v{v}"), f"expected valid tag: v{v}")
            self.assertIsNotNone(tag_schema_re.fullmatch(f"v{v}"), f"tag schema rejected v{v}")
            self.assertIsNotNone(sdk_ver_schema_re.fullmatch(f"v{v}"), f"sdk_version schema rejected v{v}")
            for pat in schema_semver_patterns:
                self.assertIsNotNone(re.fullmatch(pat, v), f"schema pattern {pat} rejected {v!r}")
            self.assertEqual(
                cm.infer_tag_from_sdk_filename(f"lamflow-v{v}-linux-x86_64.tar.gz"),
                f"v{v}",
            )

        for bad in invalid_versions:
            self.assertFalse(cm.is_strict_semver(bad), f"expected invalid SemVer 2.0.0: {bad!r}")
            self.assertFalse(cm.is_strict_semver_tag(f"v{bad}"), f"expected invalid tag: v{bad}")
            self.assertIsNone(tag_schema_re.fullmatch(f"v{bad}"), f"tag schema accepted v{bad}")
            self.assertIsNone(sdk_ver_schema_re.fullmatch(f"v{bad}"), f"sdk_version schema accepted v{bad}")
            for pat in schema_semver_patterns:
                self.assertIsNone(re.fullmatch(pat, bad), f"schema pattern {pat} accepted {bad!r}")
            with self.assertRaises(ValueError):
                cm.validate_released_sdk_tag(f"v{bad}", sdk_mode="rc_artifact")
            with self.assertRaises(ValueError):
                cm.validate_released_sdk_tag(f"v{bad}", sdk_mode="min_released_sdk")

        # Entry declared_min_lamflow_version and build-metadata hyphen is_prerelease checks
        bad_min_entry = make_entry(declared_min_lamflow_version="v0.5.1")
        self.assertTrue(any("declared_min_lamflow_version" in e for e in cm.validate_entry(bad_min_entry)))
        bad_lz_entry = make_entry(declared_min_lamflow_version="01.0.0")
        self.assertTrue(any("declared_min_lamflow_version" in e for e in cm.validate_entry(bad_lz_entry)))

        # Build metadata containing a hyphen must NOT mark release as prerelease
        build_only_entry = make_entry(sdk_version="v1.0.0+build-1")
        report = cm.assemble_matrix(
            tag="v1.0.0+build-1",
            runtime_version="1.0.0+build-1",
            source_commit=FAKE_COMMIT,
            entries=[build_only_entry],
        )
        self.assertFalse(report["release_candidate"]["is_prerelease"])

        # Tag / runtime_version mismatch must fail
        with self.assertRaises(ValueError):
            cm.assemble_matrix(
                tag="v1.0.0",
                runtime_version="1.0.1",
                source_commit=FAKE_COMMIT,
                entries=[make_entry()],
            )

    def test_missing_required_entries_fail_gate_and_never_pass_silently(self) -> None:
        req_ok = make_entry(id="sdk-consumer:linux-x86_64:rc", gate_tier="required", outcome="pass")
        report = cm.assemble_matrix(
            tag="v0.11.0-rc.1",
            runtime_version="0.11.0-rc.1",
            source_commit=FAKE_COMMIT,
            entries=[req_ok],
            required_entry_ids=[
                "sdk-consumer:linux-x86_64:rc",
                "sdk-consumer:linux-aarch64:rc",
                "plugin:lamflow-onnx:rc:linux-x86_64",
                "plugin:lamflow-onnx:min-sdk:linux-x86_64",
            ],
        )
        self.assertEqual(report["summary"]["overall_gate_status"], "fail")
        self.assertEqual(report["summary"]["required"]["total"], 4)
        self.assertEqual(report["summary"]["required"]["passed"], 1)
        self.assertEqual(report["summary"]["required"]["failed"], 3)
        missing_ids = {e["id"] for e in report["entries"] if e["outcome"] == "fail"}
        self.assertEqual(
            missing_ids,
            {
                "sdk-consumer:linux-aarch64:rc",
                "plugin:lamflow-onnx:rc:linux-x86_64",
                "plugin:lamflow-onnx:min-sdk:linux-x86_64",
            },
        )

        # CLI --require-entry with empty entries-dir still produces report and exits 1 under --strict-gate
        with tempfile.TemporaryDirectory(prefix="lamflow-missing-req-") as td:
            root = Path(td)
            empty_dir = root / "entries"
            empty_dir.mkdir()
            out_json = root / "matrix.json"
            out_md = root / "matrix.md"
            rc = cm.main([
                "assemble",
                "--tag", "v0.11.0-rc.1",
                "--commit", FAKE_COMMIT,
                "--entries-dir", str(empty_dir),
                "--require-entry", "sdk-consumer:linux-x86_64:rc",
                "--out-json", str(out_json),
                "--out-md", str(out_md),
                "--strict-gate",
            ])
            self.assertEqual(rc, 1)
            self.assertTrue(out_json.is_file())
            self.assertTrue(out_md.is_file())
            data = json.loads(out_json.read_text(encoding="utf-8"))
            self.assertEqual(data["summary"]["overall_gate_status"], "fail")

    def test_release_workflow_gates_all_publish_jobs_behind_compat_matrix(self) -> None:
        import re

        release_yml = (REPO_ROOT / ".github" / "workflows" / "release.yml").read_text(encoding="utf-8")
        compat_yml = (REPO_ROOT / ".github" / "workflows" / "compat-matrix.yml").read_text(encoding="utf-8")

        def job_block(text: str, job_name: str) -> str:
            m = re.search(rf"^  {re.escape(job_name)}:\n((?:    .*\n|\n)*)", text, re.MULTILINE)
            self.assertIsNotNone(m, f"missing job {job_name!r}")
            return m.group(1)

        stage_blk = job_block(release_yml, "stage-release")
        compat_blk = job_block(release_yml, "compat-matrix")
        gh_rel_blk = job_block(release_yml, "github-release")
        pypi_blk = job_block(release_yml, "publish")
        crates_blk = job_block(release_yml, "crates-io")

        self.assertIn("release-checksums", stage_blk)
        self.assertIn("ASSET_SIZES.json", stage_blk)
        self.assertIn("needs: [stage-release]", compat_blk)
        self.assertNotIn("needs: [github-release]", compat_blk)
        self.assertIn("candidate_sdk_source: artifact", compat_blk)
        self.assertIn("attach_to_release: false", compat_blk)

        # Every official publishing job MUST depend on compat-matrix
        self.assertRegex(gh_rel_blk, r"needs:\s*\[[^\]]*\bcompat-matrix\b")
        self.assertIn("sha256sum -c SHA256SUMS.txt", gh_rel_blk)
        self.assertIn("id-token: write", gh_rel_blk)
        self.assertIn("attestations: write", gh_rel_blk)
        self.assertIn("actions/attest-build-provenance@v4", gh_rel_blk)
        self.assertIn("scripts/release_qualification.py", gh_rel_blk)
        self.assertIn("prerelease: ${{ contains(github.ref_name, '-') }}", gh_rel_blk)
        self.assertIn("make_latest: ${{ contains(github.ref_name, '-') && 'false' || 'true' }}", gh_rel_blk)
        self.assertRegex(pypi_blk, r"needs:\s*\[[^\]]*\bcompat-matrix\b")
        self.assertRegex(crates_blk, r"needs:\s*\[[^\]]*\bcompat-matrix\b")

        # compat-matrix.yml MUST enforce all 8 Required entries (Milestone 1 + graduated Milestone 2 official plugins)
        for req_id in (
            "sdk-consumer:linux-x86_64:rc",
            "sdk-consumer:linux-aarch64:rc",
            "plugin:lamflow-onnx:rc:linux-x86_64",
            "plugin:lamflow-onnx:min-sdk:linux-x86_64",
            "plugin:lamflow-whisper:rc:linux-x86_64",
            "plugin:lamflow-ncnn:rc:linux-x86_64",
            "plugin:lamflow-llama:rc:linux-x86_64",
            "plugin:lamflow-tts:rc:linux-x86_64",
        ):
            self.assertIn(f"--require-entry {req_id}", compat_yml)
        graduated_blk = job_block(compat_yml, "official-plugins-required")
        self.assertIn("--gate-tier required", graduated_blk)
        self.assertIn("--milestone 2", compat_yml)
        self.assertIn("needs.sdk-consumer.result != 'success'", compat_yml)
        self.assertIn("needs.plugin-lamflow-onnx.result != 'success'", compat_yml)
        self.assertIn("needs.official-plugins-required.result != 'success'", compat_yml)

    def test_milestone_2_graduated_plugins_render_and_block_on_failure(self) -> None:
        m1_ok = make_entry(id="sdk-consumer:linux-x86_64:rc", gate_tier="required", milestone=1, outcome="pass")
        m2_ok = make_entry(
            id="plugin:lamflow-ncnn:rc:linux-x86_64",
            component="lamflow/lamflow-ncnn",
            kind="official_plugin",
            gate_tier="required",
            milestone=2,
            outcome="pass",
        )
        report_ok = cm.assemble_matrix(
            tag="v0.12.0-rc.1",
            runtime_version="0.12.0-rc.1",
            source_commit=FAKE_COMMIT,
            entries=[m1_ok, m2_ok],
            required_entry_ids=["sdk-consumer:linux-x86_64:rc", "plugin:lamflow-ncnn:rc:linux-x86_64"],
            active_milestone=2,
        )
        self.assertEqual(report_ok["summary"]["overall_gate_status"], "pass")
        self.assertEqual(report_ok["gate_policy"]["active_milestone"], 2)
        md = cm.render_markdown(report_ok)
        self.assertIn("Required Gates (Milestone 1 + Graduated Official Plugins)", md)

        report_missing = cm.assemble_matrix(
            tag="v0.12.0-rc.1",
            runtime_version="0.12.0-rc.1",
            source_commit=FAKE_COMMIT,
            entries=[m1_ok],
            required_entry_ids=["sdk-consumer:linux-x86_64:rc", "plugin:lamflow-tts:rc:linux-x86_64"],
            active_milestone=2,
        )
        self.assertEqual(report_missing["summary"]["overall_gate_status"], "fail")
        self.assertEqual(report_missing["summary"]["required"]["failed"], 1)

    def test_schema_json_is_valid_json(self) -> None:
        schema_path = REPO_ROOT / "docs" / "release-compat-matrix.schema.json"
        schema = json.loads(schema_path.read_text(encoding="utf-8"))
        self.assertEqual(schema["properties"]["schema_version"]["const"], 1)
        self.assertIn("matrixEntry", schema["$defs"])
        self.assertIn("gateException", schema["$defs"])

    def test_plugin_catalog_metadata_and_strict_validator(self) -> None:
        catalog = json.loads((REPO_ROOT / "docs" / "web" / "plugins.json").read_text(encoding="utf-8"))
        self.assertEqual(cm.validate_plugin_catalog(catalog), [])
        manifest_schema = json.loads(
            (REPO_ROOT / "docs" / "plugin-manifest.schema.json").read_text(encoding="utf-8")
        )
        known_features = set(
            manifest_schema["properties"]["abi"]["properties"]["required_features"]["items"]["enum"]
        )
        for plugin in catalog["plugins"]:
            for tag, rel in plugin["releases"].items():
                self.assertTrue(
                    cm.is_strict_semver(rel["min_lamflow_version"]),
                    f"{plugin['name']}@{tag} invalid min_lamflow_version: {rel.get('min_lamflow_version')!r}",
                )
                for field in ("required_features", "optional_features"):
                    self.assertIn(field, rel, f"{plugin['name']}@{tag} missing {field}")
                    self.assertIsInstance(rel[field], list)
                    for feat in rel[field]:
                        self.assertIn(
                            feat,
                            known_features,
                            f"{plugin['name']}@{tag} {field} has unknown feature {feat!r}",
                        )

        bad_catalog = json.loads(json.dumps(catalog))
        bad_catalog["plugins"][0]["releases"][bad_catalog["plugins"][0]["latest"]]["min_lamflow_version"] = "v0.5.1"
        errs = cm.validate_plugin_catalog(bad_catalog)
        self.assertTrue(any("min_lamflow_version" in e for e in errs), errs)

        build_py_text = (REPO_ROOT / "docs" / "web" / "build.py").read_text(encoding="utf-8")
        self.assertIn("compat_matrix.validate_plugin_catalog", build_py_text)

    def test_download_url_retries_transient_errors_and_writes_atomically(self) -> None:
        payload = b"lamflow-sdk-payload-bytes"
        expected_sha = hashlib.sha256(payload).hexdigest()
        attempts = {"count": 0}

        class _FakeResp(io.BytesIO):
            def __enter__(self):
                return self

            def __exit__(self, *_args):
                self.close()
                return False

        def fake_urlopen(_req, timeout=0):
            attempts["count"] += 1
            if attempts["count"] == 1:
                raise http.client.RemoteDisconnected("Remote end closed connection without response")
            if attempts["count"] == 2:
                raise urllib.error.HTTPError(
                    url="https://example.invalid/sdk.tar.gz",
                    code=503,
                    msg="Service Unavailable",
                    hdrs=None,
                    fp=None,
                )
            return _FakeResp(payload)

        with tempfile.TemporaryDirectory() as td:
            dest = Path(td) / "lamflow-v0.11.0-linux-x86_64.tar.gz"
            with mock.patch.object(cm.urllib.request, "urlopen", side_effect=fake_urlopen), mock.patch.object(
                cm.time, "sleep"
            ) as sleep_mock:
                digest, size = cm.download_url(
                    "https://example.invalid/sdk.tar.gz",
                    dest,
                    expected_sha256=expected_sha,
                    retries=4,
                    backoff_s=1.0,
                )
            self.assertEqual(attempts["count"], 3)
            self.assertEqual(digest, expected_sha)
            self.assertEqual(size, len(payload))
            self.assertEqual(dest.read_bytes(), payload)
            self.assertFalse(dest.with_name(f"{dest.name}.part").exists())
            self.assertEqual([c.args[0] for c in sleep_mock.call_args_list], [1.0, 2.0])

    def test_download_url_does_not_retry_404_or_sha_mismatch(self) -> None:
        calls = {"404": 0, "sha": 0}

        def fake_404(_req, timeout=0):
            calls["404"] += 1
            raise urllib.error.HTTPError(
                url="https://example.invalid/missing.tar.gz",
                code=404,
                msg="Not Found",
                hdrs=None,
                fp=None,
            )

        class _FakeResp(io.BytesIO):
            def __enter__(self):
                return self

            def __exit__(self, *_args):
                self.close()
                return False

        def fake_bad_sha(_req, timeout=0):
            calls["sha"] += 1
            return _FakeResp(b"tampered-bytes")

        with tempfile.TemporaryDirectory() as td:
            dest_404 = Path(td) / "missing.tar.gz"
            with mock.patch.object(cm.urllib.request, "urlopen", side_effect=fake_404), mock.patch.object(
                cm.time, "sleep"
            ) as sleep_mock:
                with self.assertRaises(urllib.error.HTTPError):
                    cm.download_url("https://example.invalid/missing.tar.gz", dest_404, retries=4, backoff_s=1.0)
            self.assertEqual(calls["404"], 1)
            self.assertEqual(sleep_mock.call_count, 0)
            self.assertFalse(dest_404.exists())

            dest_sha = Path(td) / "bad.tar.gz"
            with mock.patch.object(cm.urllib.request, "urlopen", side_effect=fake_bad_sha), mock.patch.object(
                cm.time, "sleep"
            ) as sleep_mock:
                with self.assertRaisesRegex(RuntimeError, "SHA-256 mismatch"):
                    cm.download_url(
                        "https://example.invalid/bad.tar.gz",
                        dest_sha,
                        expected_sha256="0" * 64,
                        retries=4,
                        backoff_s=1.0,
                    )
            self.assertEqual(calls["sha"], 1)
            self.assertEqual(sleep_mock.call_count, 0)
            self.assertFalse(dest_sha.exists())
            self.assertFalse(dest_sha.with_name(f"{dest_sha.name}.part").exists())

    def test_fetch_text_retries_urlerror_and_502(self) -> None:
        calls = {"count": 0}

        class _FakeResp(io.BytesIO):
            def __enter__(self):
                return self

            def __exit__(self, *_args):
                self.close()
                return False

        def fake_urlopen(_req, timeout=0):
            calls["count"] += 1
            if calls["count"] == 1:
                raise urllib.error.URLError("temporary DNS failure")
            if calls["count"] == 2:
                raise urllib.error.HTTPError(
                    url="https://example.invalid/SHA256SUMS.txt",
                    code=502,
                    msg="Bad Gateway",
                    hdrs=None,
                    fp=None,
                )
            return _FakeResp(b"ok-content")

        with mock.patch.object(cm.urllib.request, "urlopen", side_effect=fake_urlopen), mock.patch.object(
            cm.time, "sleep"
        ):
            text = cm.fetch_text("https://example.invalid/SHA256SUMS.txt", retries=4, backoff_s=0.1)
        self.assertEqual(text, "ok-content")
        self.assertEqual(calls["count"], 3)

    def test_resolve_remote_commit_and_clone_retry_transient_git_errors(self) -> None:
        ls_calls = {"count": 0}

        def fake_ls_remote(cmd, timeout=30, check=False):
            ls_calls["count"] += 1
            if ls_calls["count"] == 1:
                return subprocess.CompletedProcess(cmd, returncode=128, stdout="", stderr="fatal: Recv failure")
            return subprocess.CompletedProcess(cmd, returncode=0, stdout=f"{FAKE_COMMIT}\trefs/tags/v0.11.0\n", stderr="")

        with mock.patch.object(cm, "run_cmd", side_effect=fake_ls_remote), mock.patch.object(cm.time, "sleep"):
            sha = cm.resolve_remote_commit("lamflow/lamflow", "v0.11.0", retries=3, backoff_s=0.1)
        self.assertEqual(sha, FAKE_COMMIT)
        self.assertEqual(ls_calls["count"], 2)

        clone_calls = {"count": 0}

        with tempfile.TemporaryDirectory() as td:
            target = Path(td) / "plugin"

            def fake_clone(cmd, timeout=180, check=True):
                clone_calls["count"] += 1
                if clone_calls["count"] == 1:
                    target.mkdir(parents=True, exist_ok=True)
                    (target / "partial.tmp").write_text("partial", encoding="utf-8")
                    raise subprocess.CalledProcessError(128, cmd, output="", stderr="fatal: early EOF")
                target.mkdir(parents=True, exist_ok=True)
                (target / "plugin.yaml").write_text("schema_version: 1\n", encoding="utf-8")
                return subprocess.CompletedProcess(cmd, returncode=0, stdout="", stderr="")

            with mock.patch.object(cm, "run_cmd", side_effect=fake_clone), mock.patch.object(cm.time, "sleep"):
                cm.clone_repo_shallow("https://github.com/lamflow/lamflow-onnx.git", "v0.9.0", target, retries=3, backoff_s=0.1)
            self.assertEqual(clone_calls["count"], 2)
            self.assertTrue((target / "plugin.yaml").is_file())
            self.assertFalse((target / "partial.tmp").exists())

            # Missing remote branch must fail fast without retrying
            missing_calls = {"count": 0}

            def fake_missing_branch(cmd, timeout=180, check=True):
                missing_calls["count"] += 1
                raise subprocess.CalledProcessError(
                    128, cmd, output="", stderr="fatal: Remote branch v9.9.9 not found in upstream origin"
                )

            with mock.patch.object(cm, "run_cmd", side_effect=fake_missing_branch), mock.patch.object(cm.time, "sleep"):
                with self.assertRaises(subprocess.CalledProcessError):
                    cm.clone_repo_shallow(
                        "https://github.com/lamflow/lamflow-onnx.git", "v9.9.9", Path(td) / "missing", retries=3, backoff_s=0.1
                    )
            self.assertEqual(missing_calls["count"], 1)

    def test_release_and_compat_workflows_set_overwrite_true_on_all_upload_artifacts(self) -> None:
        for rel_path in (".github/workflows/compat-matrix.yml", ".github/workflows/release.yml"):
            lines = (REPO_ROOT / rel_path).read_text(encoding="utf-8").splitlines()
            upload_indices = [i for i, line in enumerate(lines) if "actions/upload-artifact@" in line]
            self.assertGreater(len(upload_indices), 0, f"no upload-artifact steps found in {rel_path}")
            for idx in upload_indices:
                step_indent = len(lines[idx]) - len(lines[idx].lstrip(" "))
                block = [lines[idx]]
                for line in lines[idx + 1 :]:
                    stripped = line.lstrip(" ")
                    if stripped and not stripped.startswith("#"):
                        indent = len(line) - len(stripped)
                        if indent <= step_indent:
                            break
                    block.append(line)
                block_text = "\n".join(block)
                self.assertIn(
                    "overwrite: true",
                    block_text,
                    f"upload-artifact at {rel_path}:{idx + 1} must set 'overwrite: true' for safe reruns",
                )


    def test_v0_12_0_breaking_rename_exceptions_validate_and_gate_live_cells(self) -> None:
        exc_path = REPO_ROOT / ".github" / "compat-matrix-exceptions-v0.12.0.json"
        self.assertTrue(exc_path.is_file(), "missing .github/compat-matrix-exceptions-v0.12.0.json")
        exceptions = json.loads(exc_path.read_text(encoding="utf-8"))
        excused_ids = {e["entry_id"] for e in exceptions}
        self.assertEqual(
            excused_ids,
            {
                "plugin:lamflow-onnx:min-sdk:linux-x86_64",
                "plugin:lamflow-whisper:rc:linux-x86_64",
                "plugin:lamflow-ncnn:rc:linux-x86_64",
                "plugin:lamflow-llama:rc:linux-x86_64",
                "plugin:lamflow-tts:rc:linux-x86_64",
            },
        )
        live_entries = [
            make_entry(id="sdk-consumer:linux-x86_64:rc", sdk_version="v0.12.0", gate_tier="required", milestone=1, outcome="pass"),
            make_entry(id="sdk-consumer:linux-aarch64:rc", sdk_version="v0.12.0", gate_tier="required", milestone=1, outcome="pass"),
            make_entry(
                id="plugin:lamflow-onnx:rc:linux-x86_64",
                component="lamflow/lamflow-onnx",
                kind="official_plugin",
                sdk_version="v0.12.0",
                gate_tier="required",
                milestone=1,
                outcome="pass",
            ),
        ]
        pre_rename_failures = [
            make_entry(
                id="plugin:lamflow-onnx:min-sdk:linux-x86_64",
                component="lamflow/lamflow-onnx",
                kind="official_plugin",
                sdk_mode="min_released_sdk",
                sdk_version="unresolved",
                gate_tier="required",
                milestone=1,
                support_status="failed",
                checks={"build": "fail", "production_load": "skipped", "representative_runtime_test": "skipped"},
                outcome="fail",
            ),
            *[
                make_entry(
                    id=f"plugin:{name}:rc:linux-x86_64",
                    component=f"lamflow/{name}",
                    kind="official_plugin",
                    sdk_version="v0.12.0",
                    gate_tier="required",
                    milestone=2,
                    support_status="failed",
                    checks={"build": "not_applicable", "production_load": "fail", "representative_runtime_test": "skipped"},
                    outcome="fail",
                )
                for name in ("lamflow-whisper", "lamflow-ncnn", "lamflow-llama", "lamflow-tts")
            ],
        ]
        report_pass = cm.assemble_matrix(
            tag="v0.12.0",
            runtime_version="0.12.0",
            source_commit=FAKE_COMMIT,
            entries=live_entries + pre_rename_failures,
            exceptions=exceptions,
            active_milestone=2,
        )
        self.assertEqual(report_pass["summary"]["overall_gate_status"], "pass")
        self.assertEqual(report_pass["summary"]["required"]["passed"], 3)
        self.assertEqual(report_pass["summary"]["required"]["excused"], 5)

        # Any failure on the 3 live v0.12.0 gates MUST still block the release.
        broken_live = list(live_entries)
        broken_live[2] = make_entry(
            id="plugin:lamflow-onnx:rc:linux-x86_64",
            component="lamflow/lamflow-onnx",
            kind="official_plugin",
            sdk_version="v0.12.0",
            gate_tier="required",
            milestone=1,
            support_status="failed",
            checks={"build": "fail", "production_load": "skipped", "representative_runtime_test": "skipped"},
            outcome="fail",
        )
        report_fail = cm.assemble_matrix(
            tag="v0.12.0",
            runtime_version="0.12.0",
            source_commit=FAKE_COMMIT,
            entries=broken_live + pre_rename_failures,
            exceptions=exceptions,
            active_milestone=2,
        )
        self.assertEqual(report_fail["summary"]["overall_gate_status"], "fail")


if __name__ == "__main__":
    unittest.main()
