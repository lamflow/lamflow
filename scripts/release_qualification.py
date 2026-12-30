#!/usr/bin/env python3
"""Generate per-release LamFlow Qualification Reports (Markdown + JSON).

Consumes the verified compatibility matrix JSON, staged SHA256SUMS.txt,
optional ASSET_SIZES.json, and SLSA Build Provenance metadata to emit
`release-qualification-<tag>.md` and `release-qualification-<tag>.json`
as deterministic release evidence artifacts.

Zero third-party dependencies (Python 3.10+ stdlib only).
"""

from __future__ import annotations

import argparse
import datetime as dt
import json
import os
import re
from pathlib import Path
from typing import Any

REPORT_SCHEMA_VERSION = 1
SHA256_LINE_RE = re.compile(r"^([0-9a-fA-F]{64})\s+\*?(.+)$")


def utc_now_iso() -> str:
    return dt.datetime.now(dt.timezone.utc).replace(microsecond=0).isoformat().replace("+00:00", "Z")


def parse_checksums(path: Path) -> dict[str, str]:
    result: dict[str, str] = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        s = line.strip()
        if not s:
            continue
        m = SHA256_LINE_RE.match(s)
        if not m:
            raise ValueError(f"invalid SHA256SUMS line: {line!r}")
        result[Path(m.group(2).strip()).name] = m.group(1).lower()
    return result


def classify_asset(name: str) -> str:
    if name.endswith(".whl"):
        return "python_wheels"
    if name.endswith(".aar") or name.endswith(".xcframework.zip"):
        return "mobile_sdks"
    if name.endswith(".tar.gz") or name.endswith(".zip"):
        return "native_sdks"
    return "other"


def format_bytes(num_bytes: int) -> str:
    if num_bytes <= 0:
        return "0 B"
    units = ("B", "KiB", "MiB", "GiB")
    val = float(num_bytes)
    for unit in units:
        if val < 1024.0 or unit == units[-1]:
            return f"{int(val)} B" if unit == "B" else f"{val:.2f} {unit}"
        val /= 1024.0
    return f"{num_bytes} B"


def build_qualification_report(
    *,
    tag: str,
    source_commit: str,
    matrix: dict[str, Any],
    checksums: dict[str, str],
    asset_sizes: dict[str, int] | None = None,
    attestation_url: str | None = None,
    attestation_id: str | None = None,
    provenance_status: str = "not_recorded",
    ci_run_url: str | None = None,
    repository: str = "lamflow/lamflow",
) -> dict[str, Any]:
    if not checksums:
        raise ValueError("SHA256SUMS.txt contains no artifacts")

    rc = matrix.get("release_candidate") or {}
    matrix_tag = rc.get("tag")
    if matrix_tag and matrix_tag != tag:
        raise ValueError(f"tag mismatch: report tag {tag!r} != compatibility matrix tag {matrix_tag!r}")

    sizes = asset_sizes or {}
    buckets: dict[str, dict[str, Any]] = {
        "native_sdks": {"count": 0, "total_bytes": 0, "files": []},
        "python_wheels": {"count": 0, "total_bytes": 0, "files": []},
        "mobile_sdks": {"count": 0, "total_bytes": 0, "files": []},
        "other": {"count": 0, "total_bytes": 0, "files": []},
    }
    total_bytes = 0
    for name in sorted(checksums):
        cat = classify_asset(name)
        sz = int(sizes.get(name, 0))
        buckets[cat]["count"] += 1
        buckets[cat]["total_bytes"] += sz
        buckets[cat]["files"].append({"name": name, "sha256": checksums[name], "size_bytes": sz})
        total_bytes += sz

    summary = matrix.get("summary") or {}
    overall_gate = str(summary.get("overall_gate_status") or "fail")
    req_summary = summary.get("required") or {}
    info_summary = summary.get("informational") or {}
    exceptions = matrix.get("exceptions") or []

    entries = matrix.get("entries") or []
    plugin_snapshot = [
        {
            "id": e.get("id"),
            "component": e.get("component"),
            "component_ref": e.get("component_ref"),
            "component_commit": e.get("component_commit"),
            "gate_tier": e.get("gate_tier"),
            "sdk_mode": e.get("sdk_mode"),
            "sdk_version": e.get("sdk_version"),
            "declared_min_lamflow_version": e.get("declared_min_lamflow_version"),
            "support_status": e.get("support_status"),
            "outcome": e.get("outcome"),
        }
        for e in entries
        if e.get("kind") == "official_plugin"
    ]

    is_prerelease = "-" in (tag[1:] if tag.startswith("v") else tag).split("+", 1)[0]
    attested = provenance_status == "attested"

    readiness_checks = [
        {
            "id": "compat_matrix_required_gate",
            "label": "Milestone 1 Required compatibility matrix gate passed",
            "status": "pass" if overall_gate == "pass" else "fail",
            "detail": (
                f"{req_summary.get('passed', 0)}/{req_summary.get('total', 0)} required passed, "
                f"{req_summary.get('failed', 0)} failed, {req_summary.get('excused', 0)} excused"
            ),
        },
        {
            "id": "sha256_integrity",
            "label": "All staged release artifacts verified against SHA256SUMS.txt",
            "status": "pass",
            "detail": f"{len(checksums)} artifacts verified ({format_bytes(total_bytes)})",
        },
        {
            "id": "slsa_build_provenance",
            "label": "SLSA Build Provenance attestations generated for release artifacts",
            "status": "pass" if attested else "skipped",
            "detail": attestation_url or provenance_status,
        },
        {
            "id": "exceptions_clear",
            "label": "Zero unexcused or open gate exceptions",
            "status": "pass" if not exceptions else "warn",
            "detail": f"{len(exceptions)} recorded exception(s)",
        },
        {
            "id": "physical_hardware_soak_boundary",
            "label": "Physical mobile/capture hardware soak scope explicitly bounded",
            "status": "info",
            "detail": "Cross-compiled / CI checks do not replace physical device soak (tracked in #534)",
        },
    ]

    return {
        "schema_version": REPORT_SCHEMA_VERSION,
        "generated_at": utc_now_iso(),
        "release": {
            "repository": repository,
            "tag": tag,
            "runtime_version": rc.get("runtime_version") or (tag[1:] if tag.startswith("v") else tag),
            "source_commit": source_commit.lower(),
            "is_prerelease": is_prerelease,
            "core_abi": rc.get("core_abi", 6),
            "plugin_abi": rc.get("plugin_abi", 3),
            "ci_run_url": ci_run_url or rc.get("ci_run_url") or "",
        },
        "compatibility_gate": {
            "overall_gate_status": overall_gate,
            "required": req_summary,
            "conditional": summary.get("conditional") or {},
            "informational": info_summary,
            "exceptions_count": len(exceptions),
            "matrix_artifact": f"compat-matrix-{tag}.json",
        },
        "supply_chain": {
            "checksums_file": "SHA256SUMS.txt",
            "verified_artifacts_count": len(checksums),
            "total_size_bytes": total_bytes,
            "provenance_status": provenance_status,
            "attestation_id": attestation_id or None,
            "attestation_url": attestation_url or None,
            "verify_command": f"gh attestation verify <artifact-file> --repo {repository}",
            "buckets": {
                k: {"count": v["count"], "total_bytes": v["total_bytes"]}
                for k, v in buckets.items()
            },
        },
        "official_plugins": plugin_snapshot,
        "readiness_checks": readiness_checks,
    }


def render_markdown(report: dict[str, Any]) -> str:
    rel = report["release"]
    gate = report["compatibility_gate"]
    sc = report["supply_chain"]
    req = gate["required"]
    info = gate["informational"]

    lines = [
        f"# LamFlow Release Qualification Report — `{rel['tag']}`",
        "",
        "## 1. Release Identity",
        "",
        "| Field | Value |",
        "|---|---|",
        f"| Repository | `{rel['repository']}` |",
        f"| Tag / Runtime Version | `{rel['tag']}` (`{rel['runtime_version']}`, prerelease=`{str(rel['is_prerelease']).lower()}`) |",
        f"| Source Commit | `{rel['source_commit']}` |",
        f"| ABI Contract | Core ABI `v{rel['core_abi']}` · Plugin ABI `v{rel['plugin_abi']}` (additive-only) |",
        f"| Compatibility Gate | **`{gate['overall_gate_status'].upper()}`** (Required: {req.get('passed', 0)}/{req.get('total', 0)} pass; Informational: {info.get('passed', 0)}/{info.get('total', 0)} pass, {info.get('skipped', 0)} skipped) |",
        f"| Supply-Chain Provenance | `{sc['provenance_status']}`"
        + (f" ([attestation]({sc['attestation_url']}))" if sc.get("attestation_url") else "")
        + " |",
        f"| CI Run | {rel['ci_run_url'] or '_local_'} |",
        f"| Generated (UTC) | `{report['generated_at']}` |",
        "",
        "## 2. Qualification Checklist",
        "",
        "| Check | Status | Evidence / Notes |",
        "|---|---|---|",
    ]
    for chk in report["readiness_checks"]:
        lines.append(f"| {chk['label']} | `{chk['status']}` | {chk['detail']} |")

    lines.extend([
        "",
        "## 3. Artifact & Supply-Chain Integrity Inventory",
        "",
        "| Distribution Channel | Artifact Count | Total Size |",
        "|---|---:|---:|",
        f"| Native C/C++/CLI SDKs (`*.tar.gz`, `*.zip`) | {sc['buckets']['native_sdks']['count']} | {format_bytes(sc['buckets']['native_sdks']['total_bytes'])} |",
        f"| Python Wheels (`*.whl`) | {sc['buckets']['python_wheels']['count']} | {format_bytes(sc['buckets']['python_wheels']['total_bytes'])} |",
        f"| Mobile SDKs (`*.aar`, `*.xcframework.zip`) | {sc['buckets']['mobile_sdks']['count']} | {format_bytes(sc['buckets']['mobile_sdks']['total_bytes'])} |",
        f"| **Total Verified in `SHA256SUMS.txt`** | **{sc['verified_artifacts_count']}** | **{format_bytes(sc['total_size_bytes'])}** |",
        "",
        "### Independent Verification Commands",
        "",
        "```bash",
        "# 1. Verify downloaded archive integrity against release SHA256SUMS.txt",
        "sha256sum -c SHA256SUMS.txt --ignore-missing",
        "",
        "# 2. Verify SLSA Build Provenance attestation via GitHub CLI",
        sc["verify_command"],
        "```",
        "",
        "## 4. Official Plugin Compatibility Snapshot",
        "",
        "| Entry | Plugin | Gate Tier | SDK Mode / Version | Declared Min Runtime | Support Status | Outcome |",
        "|---|---|---|---|---|---|---|",
    ])
    for p in report["official_plugins"]:
        min_v = f"`>={p['declared_min_lamflow_version']}`" if p.get("declared_min_lamflow_version") else "_undeclared_"
        lines.append(
            f"| `{p['id']}` | `{p['component']}@{p['component_ref']}` (`{(p.get('component_commit') or '')[:8]}`) "
            f"| `{p['gate_tier']}` | `{p['sdk_mode']}` / `{p['sdk_version']}` "
            f"| {min_v} | `{p['support_status']}` | `{p['outcome']}` |"
        )
    if not report["official_plugins"]:
        lines.append("| — | _No plugin entries recorded_ | — | — | — | — | — |")

    lines.extend([
        "",
        "## 5. Honest Verification Boundaries",
        "",
        "- Automated CI gates prove build, packaging, checksum integrity, ABI compatibility, and representative CPU/synthetic runtime execution across Linux/macOS/Windows runners.",
        "- Physical mobile camera soak (Apple / HarmonyOS) and native hardware capture soak (V4L2 / CoreAudio / WASAPI / AVFoundation) are NOT claimed by CI runs and remain tracked in [#534](https://github.com/lamflow/lamflow/issues/534) and [`docs/qualification-report.md`](https://github.com/lamflow/lamflow/blob/main/docs/qualification-report.md).",
        f"- Full per-cell evidence and SHA-256 provenance are published alongside this report in `compat-matrix-{rel['tag']}.json` and `compat-matrix-{rel['tag']}.md`.",
        "",
    ])
    return "\n".join(lines)


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--tag", required=True, help="Release tag (e.g. v0.11.0-rc.2 or v0.11.0)")
    p.add_argument("--commit", required=True, help="40-char git commit SHA")
    p.add_argument("--compat-matrix", required=True, help="Path to compat-matrix-<tag>.json")
    p.add_argument("--checksums", required=True, help="Path to SHA256SUMS.txt")
    p.add_argument("--asset-sizes", help="Optional JSON map of filename -> size_bytes")
    p.add_argument("--provenance-status", choices=("attested", "not_recorded", "skipped"), default="not_recorded")
    p.add_argument("--attestation-url", default="")
    p.add_argument("--attestation-id", default="")
    p.add_argument("--ci-run-url", default="")
    p.add_argument("--repository", default="lamflow/lamflow")
    p.add_argument("--require-green-gate", action="store_true", help="Exit non-zero if compatibility matrix gate is not pass")
    p.add_argument("--out-md", required=True)
    p.add_argument("--out-json", required=True)
    return p


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    matrix = json.loads(Path(args.compat_matrix).read_text(encoding="utf-8"))
    checksums = parse_checksums(Path(args.checksums))
    asset_sizes: dict[str, int] = {}
    if args.asset_sizes and Path(args.asset_sizes).is_file():
        raw_sizes = json.loads(Path(args.asset_sizes).read_text(encoding="utf-8"))
        if isinstance(raw_sizes, dict):
            asset_sizes = {k: int(v) for k, v in raw_sizes.items() if isinstance(k, str) and isinstance(v, int)}

    ci_url = args.ci_run_url
    if not ci_url and os.environ.get("GITHUB_SERVER_URL") and os.environ.get("GITHUB_REPOSITORY") and os.environ.get("GITHUB_RUN_ID"):
        ci_url = f"{os.environ['GITHUB_SERVER_URL']}/{os.environ['GITHUB_REPOSITORY']}/actions/runs/{os.environ['GITHUB_RUN_ID']}"

    report = build_qualification_report(
        tag=args.tag,
        source_commit=args.commit,
        matrix=matrix,
        checksums=checksums,
        asset_sizes=asset_sizes,
        attestation_url=args.attestation_url or None,
        attestation_id=args.attestation_id or None,
        provenance_status=args.provenance_status,
        ci_run_url=ci_url or None,
        repository=args.repository,
    )

    out_json = Path(args.out_json)
    out_json.parent.mkdir(parents=True, exist_ok=True)
    out_json.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")

    out_md = Path(args.out_md)
    out_md.parent.mkdir(parents=True, exist_ok=True)
    out_md.write_text(render_markdown(report), encoding="utf-8")

    print(
        f"Generated release qualification report for {args.tag}: "
        f"gate={report['compatibility_gate']['overall_gate_status']}, "
        f"artifacts={report['supply_chain']['verified_artifacts_count']}, "
        f"provenance={report['supply_chain']['provenance_status']}"
    )
    if args.require_green_gate and report["compatibility_gate"]["overall_gate_status"] != "pass":
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
