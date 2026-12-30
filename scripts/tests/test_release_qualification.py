#!/usr/bin/env python3
"""Unit tests for scripts/release_qualification.py."""

from __future__ import annotations

import hashlib
import json
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / "scripts"))

import release_qualification as rq  # noqa: E402


class ReleaseQualificationTests(unittest.TestCase):
    def _sample_matrix(self, overall: str = "pass") -> dict:
        return {
            "schema_version": 1,
            "generated_at": "2026-12-27T08:00:00Z",
            "release_candidate": {
                "repository": "lamflow/lamflow",
                "tag": "v0.11.0-rc.2",
                "runtime_version": "0.11.0-rc.2",
                "source_commit": "a" * 40,
                "core_abi": 6,
                "plugin_abi": 3,
                "is_prerelease": True,
                "ci_run_url": "https://github.com/lamflow/lamflow/actions/runs/999",
            },
            "summary": {
                "overall_gate_status": overall,
                "required": {"total": 4, "passed": 4 if overall == "pass" else 3, "failed": 0 if overall == "pass" else 1, "skipped": 0, "excused": 0},
                "conditional": {"total": 0, "passed": 0, "failed": 0, "skipped": 0, "excused": 0},
                "informational": {"total": 6, "passed": 4, "failed": 0, "skipped": 2, "excused": 0},
            },
            "entries": [
                {
                    "id": "plugin:lamflow-onnx:rc:linux-x86_64",
                    "component": "lamflow/lamflow-onnx",
                    "kind": "official_plugin",
                    "gate_tier": "required",
                    "sdk_mode": "rc_artifact",
                    "sdk_version": "v0.11.0-rc.2",
                    "component_ref": "v0.9.0",
                    "component_commit": "b" * 40,
                    "declared_min_lamflow_version": "0.5.1",
                    "support_status": "runtime_tested",
                    "outcome": "pass",
                }
            ],
            "exceptions": [],
        }

    def test_generates_json_and_markdown_with_provenance_and_sizes(self) -> None:
        with tempfile.TemporaryDirectory(prefix="lamflow-rq-test-") as td:
            d = Path(td)
            matrix_path = d / "compat-matrix-v0.11.0-rc.2.json"
            matrix_path.write_text(json.dumps(self._sample_matrix("pass")), encoding="utf-8")

            h1 = hashlib.sha256(b"sdk").hexdigest()
            h2 = hashlib.sha256(b"whl").hexdigest()
            h3 = hashlib.sha256(b"xc").hexdigest()
            sums = d / "SHA256SUMS.txt"
            sums.write_text(
                f"{h1}  lamflow-v0.11.0-rc.2-linux-x86_64.tar.gz\n"
                f"{h2}  lamflow-0.11.0rc2-cp312-manylinux_x86_64.whl\n"
                f"{h3}  CLamFlow-v0.11.0-rc.2.xcframework.zip\n",
                encoding="utf-8",
            )
            sizes = d / "ASSET_SIZES.json"
            sizes.write_text(
                json.dumps({
                    "lamflow-v0.11.0-rc.2-linux-x86_64.tar.gz": 10_485_760,
                    "lamflow-0.11.0rc2-cp312-manylinux_x86_64.whl": 5_242_880,
                    "CLamFlow-v0.11.0-rc.2.xcframework.zip": 20_971_520,
                }),
                encoding="utf-8",
            )

            out_md = d / "release-qualification-v0.11.0-rc.2.md"
            out_json = d / "release-qualification-v0.11.0-rc.2.json"
            rc = rq.main([
                "--tag", "v0.11.0-rc.2",
                "--commit", "a" * 40,
                "--compat-matrix", str(matrix_path),
                "--checksums", str(sums),
                "--asset-sizes", str(sizes),
                "--provenance-status", "attested",
                "--attestation-url", "https://github.com/lamflow/lamflow/attestations/12345",
                "--attestation-id", "12345",
                "--require-green-gate",
                "--out-md", str(out_md),
                "--out-json", str(out_json),
            ])
            self.assertEqual(rc, 0)
            rep = json.loads(out_json.read_text(encoding="utf-8"))
            self.assertEqual(rep["supply_chain"]["verified_artifacts_count"], 3)
            self.assertEqual(rep["supply_chain"]["total_size_bytes"], 36_700_160)
            self.assertEqual(rep["supply_chain"]["buckets"]["native_sdks"]["count"], 1)
            self.assertEqual(rep["supply_chain"]["buckets"]["python_wheels"]["count"], 1)
            self.assertEqual(rep["supply_chain"]["buckets"]["mobile_sdks"]["count"], 1)
            self.assertEqual(rep["supply_chain"]["provenance_status"], "attested")

            md = out_md.read_text(encoding="utf-8")
            self.assertIn("gh attestation verify <artifact-file> --repo lamflow/lamflow", md)
            self.assertIn("https://github.com/lamflow/lamflow/attestations/12345", md)
            self.assertIn(">=0.5.1", md)
            self.assertIn("#534", md)

    def test_require_green_gate_fails_closed_on_red_matrix(self) -> None:
        with tempfile.TemporaryDirectory(prefix="lamflow-rq-fail-") as td:
            d = Path(td)
            matrix_path = d / "compat-matrix-v0.11.0-rc.2.json"
            matrix_path.write_text(json.dumps(self._sample_matrix("fail")), encoding="utf-8")
            sums = d / "SHA256SUMS.txt"
            sums.write_text(f"{'0' * 64}  lamflow-v0.11.0-rc.2-linux-x86_64.tar.gz\n", encoding="utf-8")
            rc = rq.main([
                "--tag", "v0.11.0-rc.2",
                "--commit", "a" * 40,
                "--compat-matrix", str(matrix_path),
                "--checksums", str(sums),
                "--require-green-gate",
                "--out-md", str(d / "out.md"),
                "--out-json", str(d / "out.json"),
            ])
            self.assertEqual(rc, 1)


if __name__ == "__main__":
    unittest.main()
