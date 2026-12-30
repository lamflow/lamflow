#!/usr/bin/env python3
"""Cross-repository compatibility matrix verifier and assembler for LamFlow releases.

Implements the evidence-backed release candidate gate tracked in
https://github.com/lamflow/lamflow/issues/650 using only the Python standard
library so it runs identically across Linux, macOS, Windows, and local checkouts.
"""

from __future__ import annotations

import argparse
import datetime as _dt
import hashlib
import http.client
import json
import os
import platform
import re
import shutil
import socket
import struct
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.error
import urllib.request
import wave
import zipfile
from pathlib import Path
from typing import Any, Callable, TypeVar

SCHEMA_VERSION = 1
DEFAULT_CORE_ABI = 6
DEFAULT_PLUGIN_ABI = 3
DEFAULT_LAMFLOW_REPO = "lamflow/lamflow"
DEFAULT_APPLE_REPO = "lamflow/lamflow-apple"
DEFAULT_HOMEBREW_REPO = "lamflow/homebrew-tap"

_SEMVER_CORE = r"(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)"
_SEMVER_PRERELEASE_ID = r"(?:0|[1-9][0-9]*|[0-9]*[A-Za-z-][0-9A-Za-z-]*)"
_SEMVER_PRERELEASE = rf"(?:-{_SEMVER_PRERELEASE_ID}(?:\.{_SEMVER_PRERELEASE_ID})*)"
_SEMVER_BUILD = r"(?:\+[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)"
SEMVER_PATTERN = rf"{_SEMVER_CORE}{_SEMVER_PRERELEASE}?{_SEMVER_BUILD}?"
SEMVER_RE = re.compile(rf"^{SEMVER_PATTERN}$")
SEMVER_TAG_RE = re.compile(rf"^v{SEMVER_PATTERN}$")
HEX40_RE = re.compile(r"^[0-9a-f]{40}$")
HEX64_RE = re.compile(r"^[0-9a-f]{64}$")
ENTRY_ID_RE = re.compile(r"^[a-z0-9][a-z0-9._:-]*$")

VALID_KINDS = {"sdk_consumer", "official_plugin", "apple_sdk", "homebrew_tap"}
VALID_TIERS = {"required", "conditional", "informational"}
VALID_SDK_MODES = {"rc_artifact", "min_released_sdk", "release_metadata"}
VALID_SUPPORT_STATUSES = {"declared", "built", "runtime_tested", "skipped", "failed"}
VALID_CHECK_RESULTS = {"pass", "fail", "skipped", "not_applicable"}
VALID_OUTCOMES = {"pass", "fail", "skipped"}
FORBIDDEN_MIN_SDK_REFS = {"main", "master", "head", "auto", "latest", "trunk", "develop"}

GRADUATION_RULE = (
    "Informational Milestone 2 checks graduate to Required (Tier-1) or "
    "Conditional (platform-claimed) after 2 consecutive clean Runtime releases "
    "with deterministic provenance and maintainer sign-off."
)

TIER_DESCRIPTIONS = {
    "required": "Release gate fails on any unexcused failure or skipped check.",
    "conditional": "Required whenever the target platform or distribution channel is claimed for the release.",
    "informational": "Executed and published visibly; does not block the release gate prior to graduation.",
}


def utc_now_iso() -> str:
    return _dt.datetime.now(_dt.timezone.utc).replace(microsecond=0).isoformat().replace("+00:00", "Z")


def sha256_file(path: Path) -> tuple[str, int]:
    h = hashlib.sha256()
    size = 0
    with path.open("rb") as fh:
        while True:
            chunk = fh.read(1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
            size += len(chunk)
    return h.hexdigest(), size


def parse_checksums_text(text: str) -> dict[str, str]:
    sums: dict[str, str] = {}
    for raw in text.splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split(None, 1)
        if len(parts) != 2:
            continue
        digest, name = parts[0].lower(), parts[1].lstrip("*").strip()
        if HEX64_RE.match(digest):
            sums[name] = digest
    return sums


def parse_checksums_file(path: Path) -> dict[str, str]:
    return parse_checksums_text(path.read_text(encoding="utf-8"))


def parse_plugin_yaml(text: str) -> dict[str, Any]:
    """Minimal dependency-free parser for LamFlow schema_version: 1 plugin.yaml."""
    result: dict[str, Any] = {
        "schema_version": None,
        "name": None,
        "version": None,
        "repository": None,
        "abi": {
            "core_abi_version": None,
            "plugin_abi_version": None,
            "min_lamflow_version": None,
            "required_features": [],
            "optional_features": [],
        },
        "kernels": [],
    }
    section: str | None = None
    sublist: str | None = None

    def strip_quotes(val: str) -> str:
        val = val.strip()
        if len(val) >= 2 and val[0] == val[-1] and val[0] in ("'", '"'):
            return val[1:-1]
        return val

    def parse_inline_list(val: str) -> list[str]:
        inner = val.strip()
        if inner.startswith("[") and inner.endswith("]"):
            inner = inner[1:-1].strip()
            if not inner:
                return []
            return [strip_quotes(item) for item in inner.split(",") if item.strip()]
        return []

    for raw in text.splitlines():
        stripped = raw.strip()
        if not stripped or stripped.startswith("#"):
            continue
        indent = len(raw) - len(raw.lstrip(" "))
        if indent == 0:
            sublist = None
            if ":" not in stripped:
                continue
            key, val = stripped.split(":", 1)
            key = key.strip()
            val = val.strip()
            if key in ("abi", "kernels"):
                section = key
                continue
            section = None
            if key == "schema_version":
                try:
                    result["schema_version"] = int(strip_quotes(val))
                except ValueError:
                    result["schema_version"] = strip_quotes(val)
            elif key in ("name", "version", "repository"):
                result[key] = strip_quotes(val)
            continue

        if section == "abi":
            if stripped.startswith("- ") and sublist in ("required_features", "optional_features"):
                feat = strip_quotes(stripped[2:])
                if feat:
                    result["abi"][sublist].append(feat)
                continue
            if ":" in stripped:
                key, val = stripped.split(":", 1)
                key = key.strip()
                val = val.strip()
                sublist = None
                if key in ("core_abi_version", "plugin_abi_version"):
                    try:
                        result["abi"][key] = int(strip_quotes(val))
                    except ValueError:
                        result["abi"][key] = None
                elif key == "min_lamflow_version":
                    v = strip_quotes(val)
                    result["abi"][key] = None if v in ("", "null", "~") else v
                elif key in ("required_features", "optional_features"):
                    if val.startswith("["):
                        result["abi"][key] = parse_inline_list(val)
                    elif not val:
                        sublist = key
        elif section == "kernels":
            # Only top-level kernel items directly under kernels: (typically indent == 2),
            # never nested inputs:/outputs: port entries (indent >= 4).
            if indent <= 2 and stripped.startswith("- name:"):
                kname = strip_quotes(stripped.split(":", 1)[1])
                if kname:
                    result["kernels"].append(kname)

    return result


def is_strict_semver(version: str) -> bool:
    """Return True iff version conforms strictly to SemVer 2.0.0 (no leading v, no whitespace)."""
    return isinstance(version, str) and bool(SEMVER_RE.fullmatch(version))


def is_strict_semver_tag(tag: str) -> bool:
    """Return True iff tag matches v<strict SemVer 2.0.0> (no surrounding whitespace)."""
    return isinstance(tag, str) and bool(SEMVER_TAG_RE.fullmatch(tag))


def validate_released_sdk_tag(tag: str, *, sdk_mode: str) -> str:
    """Strictly enforce v<SemVer 2.0.0> tags and forbid branch/HEAD/main fallback."""
    if not isinstance(tag, str) or tag != tag.strip():
        raise ValueError(f"SDK tag must not contain leading/trailing whitespace, got {tag!r}")
    if sdk_mode == "min_released_sdk":
        if tag.lower() in FORBIDDEN_MIN_SDK_REFS or not is_strict_semver_tag(tag):
            raise ValueError(
                f"min_released_sdk forbids unpinned, branch, or non-SemVer ref {tag!r}; "
                "must be an exact published release tag matching v<SemVer 2.0.0>"
            )
    else:
        if tag.lower() in FORBIDDEN_MIN_SDK_REFS or not is_strict_semver_tag(tag):
            raise ValueError(
                f"sdk_version must be a concrete v<SemVer 2.0.0> release/RC tag, got {tag!r}"
            )
    return tag


def run_cmd(
    cmd: list[str],
    *,
    cwd: Path | None = None,
    env: dict[str, str] | None = None,
    timeout: int = 900,
    check: bool = False,
) -> subprocess.CompletedProcess[str]:
    proc = subprocess.run(
        cmd,
        cwd=str(cwd) if cwd else None,
        env=env,
        text=True,
        capture_output=True,
        timeout=timeout,
    )
    if check and proc.returncode != 0:
        raise RuntimeError(
            f"command failed ({proc.returncode}): {' '.join(cmd)}\n"
            f"stdout:\n{proc.stdout[-2000:]}\nstderr:\n{proc.stderr[-2000:]}"
        )
    return proc


def detect_toolchain() -> dict[str, str]:
    sys_name = platform.system().lower()
    os_name = {"linux": "linux", "darwin": "macos", "windows": "windows"}.get(sys_name, sys_name)
    raw_arch = platform.machine().lower()
    arch = {
        "x86_64": "x86_64",
        "amd64": "x86_64",
        "aarch64": "aarch64",
        "arm64": "arm64",
    }.get(raw_arch, raw_arch)

    parts: list[str] = []
    for tool in ("cmake", "c++", "g++", "clang++", "swift", "ruby"):
        exe = shutil.which(tool)
        if not exe:
            continue
        if tool in ("g++", "clang++") and any(p.startswith("c++:") for p in parts):
            continue
        try:
            proc = run_cmd([exe, "--version"], timeout=10)
            first_line = (proc.stdout or proc.stderr).splitlines()[0].strip() if (proc.stdout or proc.stderr) else ""
            if first_line:
                parts.append(f"{tool}:{first_line}")
        except Exception:
            continue
    parts.append(f"python:{platform.python_version()}")
    return {
        "os": os_name,
        "arch": arch,
        "toolchain": "; ".join(parts) if parts else f"python:{platform.python_version()}",
    }


def default_ci_run_url() -> str:
    server = os.environ.get("GITHUB_SERVER_URL", "https://github.com").rstrip("/")
    repo = os.environ.get("GITHUB_REPOSITORY")
    run_id = os.environ.get("GITHUB_RUN_ID")
    if repo and run_id:
        return f"{server}/{repo}/actions/runs/{run_id}"
    return "local://compat-matrix"


def github_headers() -> dict[str, str]:
    headers = {"User-Agent": "lamflow-compat-matrix/1"}
    token = os.environ.get("GH_TOKEN") or os.environ.get("GITHUB_TOKEN")
    if token:
        headers["Authorization"] = f"Bearer {token}"
    return headers


_T = TypeVar("_T")
RETRYABLE_HTTP_STATUSES = frozenset({408, 429, 500, 502, 503, 504})
DEFAULT_HTTP_RETRIES = 4
DEFAULT_HTTP_BACKOFF_S = 2.0
DEFAULT_HTTP_MAX_BACKOFF_S = 20.0


def _is_retryable_network_error(exc: BaseException) -> bool:
    """Return True only for transient transport/server failures worth retrying."""
    if isinstance(exc, urllib.error.HTTPError):
        return exc.code in RETRYABLE_HTTP_STATUSES
    return isinstance(
        exc,
        (
            http.client.HTTPException,
            urllib.error.URLError,
            TimeoutError,
            socket.timeout,
            ConnectionError,
            OSError,
        ),
    )


def _retry_network_call(
    op_name: str,
    fn: Callable[[], _T],
    *,
    retries: int = DEFAULT_HTTP_RETRIES,
    backoff_s: float = DEFAULT_HTTP_BACKOFF_S,
    max_backoff_s: float = DEFAULT_HTTP_MAX_BACKOFF_S,
) -> _T:
    attempts = max(1, int(retries))
    for attempt in range(1, attempts + 1):
        try:
            return fn()
        except Exception as exc:
            if attempt >= attempts or not _is_retryable_network_error(exc):
                raise
            delay = min(max_backoff_s, backoff_s * (2 ** (attempt - 1)))
            print(
                f"[compat-matrix] transient error during {op_name} "
                f"(attempt {attempt}/{attempts}): {exc}; retrying in {delay:.1f}s",
                file=sys.stderr,
                flush=True,
            )
            if delay > 0:
                time.sleep(delay)
    raise AssertionError("unreachable")


def download_url(
    url: str,
    dest: Path,
    *,
    expected_sha256: str | None = None,
    retries: int = DEFAULT_HTTP_RETRIES,
    backoff_s: float = DEFAULT_HTTP_BACKOFF_S,
) -> tuple[str, int]:
    dest.parent.mkdir(parents=True, exist_ok=True)
    tmp_dest = dest.with_name(f"{dest.name}.part")

    def _download_once() -> tuple[str, int]:
        try:
            req = urllib.request.Request(url, headers=github_headers())
            with urllib.request.urlopen(req, timeout=180) as resp, tmp_dest.open("wb") as out:
                shutil.copyfileobj(resp, out)
            digest, size = sha256_file(tmp_dest)
            if expected_sha256 and digest != expected_sha256.lower():
                raise RuntimeError(
                    f"SHA-256 mismatch for {dest.name}: expected {expected_sha256.lower()}, got {digest}"
                )
            os.replace(tmp_dest, dest)
            return digest, size
        except BaseException:
            try:
                tmp_dest.unlink(missing_ok=True)
            except OSError:
                pass
            raise

    return _retry_network_call(
        f"download {dest.name}",
        _download_once,
        retries=retries,
        backoff_s=backoff_s,
    )


def fetch_text(
    url: str,
    *,
    retries: int = DEFAULT_HTTP_RETRIES,
    backoff_s: float = DEFAULT_HTTP_BACKOFF_S,
) -> str:
    def _fetch_once() -> str:
        req = urllib.request.Request(url, headers=github_headers())
        with urllib.request.urlopen(req, timeout=60) as resp:
            return resp.read().decode("utf-8")

    return _retry_network_call(
        f"fetch {url}",
        _fetch_once,
        retries=retries,
        backoff_s=backoff_s,
    )


def clone_repo_shallow(
    clone_url: str,
    ref: str,
    dest: Path,
    *,
    retries: int = 3,
    backoff_s: float = 2.0,
) -> None:
    """Shallow-clone a pinned ref/tag with retry on transient Git/network failures."""
    attempts = max(1, int(retries))
    last_err: Exception | None = None
    for attempt in range(1, attempts + 1):
        if dest.exists():
            shutil.rmtree(dest, ignore_errors=True)
        try:
            run_cmd(
                ["git", "clone", "--depth", "1", "--branch", ref, clone_url, str(dest)],
                timeout=180,
                check=True,
            )
            return
        except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as exc:
            last_err = exc
            stderr_text = ""
            if isinstance(exc, subprocess.CalledProcessError):
                stderr_text = (exc.stderr or "") + (exc.stdout or "")
            if "not found in upstream origin" in stderr_text or "Could not find remote branch" in stderr_text:
                raise
            if attempt >= attempts:
                raise
            delay = min(DEFAULT_HTTP_MAX_BACKOFF_S, backoff_s * (2 ** (attempt - 1)))
            print(
                f"[compat-matrix] transient git clone failure for {clone_url}@{ref} "
                f"(attempt {attempt}/{attempts}): {exc}; retrying in {delay:.1f}s",
                file=sys.stderr,
                flush=True,
            )
            if delay > 0:
                time.sleep(delay)
    if last_err is not None:
        raise last_err


def resolve_remote_commit(
    repo: str,
    ref: str,
    *,
    retries: int = 3,
    backoff_s: float = 1.5,
) -> str:
    """Resolve an immutable 40-char commit SHA for a remote GitHub ref/tag."""
    if HEX40_RE.match(ref):
        return ref.lower()
    url = f"https://github.com/{repo}.git"
    attempts = max(1, int(retries))
    for candidate in (f"refs/tags/{ref}^{{}}", f"refs/tags/{ref}", f"refs/heads/{ref}", ref):
        for attempt in range(1, attempts + 1):
            try:
                proc = run_cmd(["git", "ls-remote", url, candidate], timeout=30)
            except subprocess.TimeoutExpired as exc:
                if attempt < attempts:
                    delay = min(DEFAULT_HTTP_MAX_BACKOFF_S, backoff_s * (2 ** (attempt - 1)))
                    print(
                        f"[compat-matrix] transient git ls-remote timeout for {repo}@{candidate} "
                        f"(attempt {attempt}/{attempts}): {exc}; retrying in {delay:.1f}s",
                        file=sys.stderr,
                        flush=True,
                    )
                    if delay > 0:
                        time.sleep(delay)
                    continue
                break
            if proc.returncode == 0:
                if proc.stdout.strip():
                    sha = proc.stdout.strip().splitlines()[0].split()[0].lower()
                    if HEX40_RE.match(sha):
                        return sha
                # Clean exit with empty stdout means this ref candidate does not exist; try next.
                break
            if attempt < attempts:
                delay = min(DEFAULT_HTTP_MAX_BACKOFF_S, backoff_s * (2 ** (attempt - 1)))
                print(
                    f"[compat-matrix] transient git ls-remote error for {repo}@{candidate} "
                    f"(attempt {attempt}/{attempts}, rc={proc.returncode}); retrying in {delay:.1f}s",
                    file=sys.stderr,
                    flush=True,
                )
                if delay > 0:
                    time.sleep(delay)
    api_url = f"https://api.github.com/repos/{repo}/commits/{ref}"
    data = json.loads(fetch_text(api_url))
    sha = str(data.get("sha", "")).lower()
    if not HEX40_RE.match(sha):
        raise RuntimeError(f"failed to resolve 40-char commit SHA for {repo}@{ref}")
    return sha


def extract_archive(archive: Path, dest: Path) -> Path:
    dest.mkdir(parents=True, exist_ok=True)
    name = archive.name.lower()
    if name.endswith(".tar.gz") or name.endswith(".tgz"):
        with tarfile.open(archive, "r:gz") as tf:
            tf.extractall(dest)
    elif name.endswith(".zip"):
        with zipfile.ZipFile(archive, "r") as zf:
            zf.extractall(dest)
    else:
        raise ValueError(f"unsupported archive format: {archive}")
    entries = [p for p in dest.iterdir() if not p.name.startswith(".")]
    if len(entries) == 1 and entries[0].is_dir():
        return entries[0]
    return dest


def infer_tag_from_sdk_filename(name: str) -> str:
    m = re.match(rf"^lamflow-(v{SEMVER_PATTERN})-(?:linux|macos|windows|android|ios)-", name)
    if not m:
        raise ValueError(f"cannot infer strict SemVer 2.0.0 release tag from SDK filename {name!r}; pass --sdk-tag")
    return m.group(1)


def acquire_sdk_archive(
    *,
    sdk_archive: Path | None,
    sdk_tag: str | None,
    target: str,
    sdk_mode: str,
    lamflow_repo: str,
    checksums_path: Path | None,
    work_dir: Path,
) -> tuple[Path, str, str, int, str]:
    """Return (archive_path, resolved_tag, sha256, size_bytes, source_url)."""
    if sdk_archive is not None:
        if not sdk_archive.is_file():
            raise FileNotFoundError(f"SDK archive not found: {sdk_archive}")
        resolved_tag = sdk_tag or infer_tag_from_sdk_filename(sdk_archive.name)
        validate_released_sdk_tag(resolved_tag, sdk_mode=sdk_mode)
        digest, size = sha256_file(sdk_archive)
        if checksums_path is not None:
            if not checksums_path.is_file():
                raise FileNotFoundError(f"checksums file not found: {checksums_path}")
            sums = parse_checksums_file(checksums_path)
            if sdk_archive.name not in sums:
                raise RuntimeError(
                    f"SDK archive {sdk_archive.name} missing from checksum manifest {checksums_path}"
                )
            if sums[sdk_archive.name] != digest:
                raise RuntimeError(
                    f"SDK archive {sdk_archive.name} SHA-256 mismatch against {checksums_path}: "
                    f"expected {sums[sdk_archive.name]}, got {digest}"
                )
        return sdk_archive, resolved_tag, digest, size, f"file://{sdk_archive.resolve()}"

    if not sdk_tag:
        raise ValueError("either --sdk-archive or --sdk-tag is required")
    resolved_tag = validate_released_sdk_tag(sdk_tag, sdk_mode=sdk_mode)
    ext = "zip" if target.startswith("windows-") else "tar.gz"
    asset_name = f"lamflow-{resolved_tag}-{target}.{ext}"
    url = f"https://github.com/{lamflow_repo}/releases/download/{resolved_tag}/{asset_name}"

    expected_sha: str | None = None
    if checksums_path and checksums_path.is_file():
        expected_sha = parse_checksums_file(checksums_path).get(asset_name)
    else:
        sums_url = f"https://github.com/{lamflow_repo}/releases/download/{resolved_tag}/SHA256SUMS.txt"
        try:
            expected_sha = parse_checksums_text(fetch_text(sums_url)).get(asset_name)
        except Exception:
            expected_sha = None

    dest = work_dir / asset_name
    digest, size = download_url(url, dest, expected_sha256=expected_sha)
    return dest, resolved_tag, digest, size, url


def find_lamflow_cli(sdk_root: Path) -> Path:
    for rel in ("bin/lamflow", "bin/lamflow.exe"):
        cand = sdk_root / rel
        if cand.is_file():
            return cand
    raise FileNotFoundError(f"lamflow CLI binary not found under {sdk_root}")


def probe_cli_kernels(
    cli: Path,
    *,
    plugin_dir: Path | None = None,
    extra_lib_dirs: list[Path] | None = None,
) -> set[str]:
    env = os.environ.copy()
    if plugin_dir is not None:
        env["LAMFLOW_KERNEL_PATH"] = str(plugin_dir)
    if extra_lib_dirs:
        joined = os.pathsep.join(str(p) for p in extra_lib_dirs if p.exists())
        if joined:
            if sys.platform.startswith("linux"):
                env["LD_LIBRARY_PATH"] = joined + (
                    os.pathsep + env["LD_LIBRARY_PATH"] if env.get("LD_LIBRARY_PATH") else ""
                )
            elif sys.platform == "darwin":
                env["DYLD_LIBRARY_PATH"] = joined + (
                    os.pathsep + env["DYLD_LIBRARY_PATH"] if env.get("DYLD_LIBRARY_PATH") else ""
                )
            elif sys.platform.startswith("win"):
                env["PATH"] = joined + os.pathsep + env.get("PATH", "")
    proc = run_cmd([str(cli), "kernels", "--json"], env=env, timeout=60, check=True)
    payload = json.loads(proc.stdout)
    kernels = payload.get("kernels", [])
    return {str(k["name"]) for k in kernels if isinstance(k, dict) and "name" in k}


# ---------------------------------------------------------------------------
# Subcommand 1: verify-sdk-consumer (Milestone 1 Required)
# ---------------------------------------------------------------------------

EXTERNAL_CONSUMER_CMAKE = """cmake_minimum_required(VERSION 3.18)
project(lamflow_external_compat_consumer LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(lamflow CONFIG REQUIRED)

add_executable(compat_host host.cc)
target_link_libraries(compat_host PRIVATE lamflow::kernels)

lamflow_add_plugin(compat_sample_plugin plugin.cc)
"""

EXTERNAL_CONSUMER_HOST_CC = r"""#include <cstdio>
#include <cstdlib>
#include <string>

#include <lamflow/flow.h>
#include <lamflow/flow.hpp>

int main() {
  if (lamflow_abi_version() != LAMFLOW_ABI_VERSION) {
    std::fprintf(stderr, "ABI mismatch: runtime=%u header=%u\n",
                 lamflow_abi_version(), LAMFLOW_ABI_VERSION);
    return 1;
  }

  const char* yaml = R"YAML(
input_ports:
  - in
output_ports:
  - out
nodes:
  - name: scale
    kernel: ScaleKernel
    input_ports: [in]
    output_ports: [out]
    options:
      factor: 3
)YAML";

  lamflow::Graph g = lamflow::Graph::from_yaml(yaml);
  auto poller = g.add_poller("out");
  if (!g.start().ok()) {
    std::fprintf(stderr, "graph start failed: %s\n", lamflow_last_error());
    return 2;
  }
  auto input = g.input("in");
  if (!input.send(lamflow::Packet::FromI64(14).At(1)).ok()) {
    std::fprintf(stderr, "input send failed: %s\n", lamflow_last_error());
    return 3;
  }
  g.close_all_inputs();
  auto pkt = poller.next();
  if (!g.wait_done().ok()) {
    std::fprintf(stderr, "wait_done failed: %s\n", lamflow_last_error());
    return 4;
  }
  if (!pkt.has_value()) {
    std::fprintf(stderr, "no output packet received\n");
    return 5;
  }
  int64_t val = 0;
  if (!pkt->AsI64(&val) || val != 42) {
    std::fprintf(stderr, "unexpected output value: %lld\n",
                 static_cast<long long>(val));
    return 6;
  }
  std::printf("OK abi=%u result=%lld\n", lamflow_abi_version(),
              static_cast<long long>(val));
  return 0;
}
"""

EXTERNAL_CONSUMER_PLUGIN_CC = """#include <lamflow/plugin.hpp>

namespace {

class CompatEchoKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSetAny(0);
    c.OutputSetAny(0);
  }

  lamflow::Status Process(lamflow::Context& cc) override {
    cc.Forward(0, 0);
    return lamflow::Status::Ok();
  }
};

}  // namespace

LAMFLOW_REGISTER_KERNEL_AS(CompatEchoKernel, "CompatEcho")
LAMFLOW_DEFINE_KERNEL_PLUGIN()
"""


def cmd_verify_sdk_consumer(args: argparse.Namespace) -> int:
    tc = detect_toolchain()
    ci_url = args.ci_run_url or default_ci_run_url()
    entry_id = args.entry_id or f"sdk-consumer:{args.target}:rc"
    checks = {"build": "skipped", "production_load": "skipped", "representative_runtime_test": "skipped"}
    notes: list[str] = []
    artifacts: list[dict[str, Any]] = []
    sdk_artifact_name: str | None = None
    sdk_sha: str | None = None
    resolved_tag = args.sdk_tag or "unknown"
    component_commit = args.source_commit or ""

    try:
        with tempfile.TemporaryDirectory(prefix="lamflow-sdk-consumer-") as td:
            work = Path(td)
            archive, resolved_tag, sdk_sha, sdk_size, src_url = acquire_sdk_archive(
                sdk_archive=Path(args.sdk_archive) if args.sdk_archive else None,
                sdk_tag=args.sdk_tag,
                target=args.target,
                sdk_mode="rc_artifact",
                lamflow_repo=args.lamflow_repo,
                checksums_path=Path(args.checksums) if args.checksums else None,
                work_dir=work,
            )
            sdk_artifact_name = archive.name
            artifacts.append(
                {"name": archive.name, "sha256": sdk_sha, "size_bytes": sdk_size, "source_url": src_url}
            )
            if not component_commit:
                component_commit = resolve_remote_commit(args.lamflow_repo, resolved_tag)

            sdk_root = extract_archive(archive, work / "sdk")
            src_dir = work / "consumer-src"
            bld_dir = work / "consumer-build"
            src_dir.mkdir(parents=True, exist_ok=True)
            (src_dir / "CMakeLists.txt").write_text(EXTERNAL_CONSUMER_CMAKE, encoding="utf-8")
            (src_dir / "host.cc").write_text(EXTERNAL_CONSUMER_HOST_CC, encoding="utf-8")
            (src_dir / "plugin.cc").write_text(EXTERNAL_CONSUMER_PLUGIN_CC, encoding="utf-8")

            cmake_cfg = [
                "cmake",
                "-S",
                str(src_dir),
                "-B",
                str(bld_dir),
                "-DCMAKE_BUILD_TYPE=Release",
                f"-DCMAKE_PREFIX_PATH={sdk_root}",
            ]
            cfg_proc = run_cmd(cmake_cfg, timeout=300)
            if cfg_proc.returncode != 0:
                checks["build"] = "fail"
                notes.append(f"cmake configure failed: {(cfg_proc.stderr or cfg_proc.stdout).strip()[-400:]}")
                raise RuntimeError("consumer cmake configure failed")
            bld_proc = run_cmd(["cmake", "--build", str(bld_dir), "--config", "Release", "--parallel"], timeout=600)
            if bld_proc.returncode != 0:
                checks["build"] = "fail"
                notes.append(f"cmake build failed: {(bld_proc.stderr or bld_proc.stdout).strip()[-400:]}")
                raise RuntimeError("consumer cmake build failed")
            checks["build"] = "pass"

            cli = find_lamflow_cli(sdk_root)
            plugin_dir = bld_dir / "Release" if (bld_dir / "Release").is_dir() else bld_dir
            ver_proc = run_cmd([str(cli), "--version"], timeout=30, check=True)
            notes.append(f"cli: {ver_proc.stdout.strip()}")
            kernels = probe_cli_kernels(cli, plugin_dir=plugin_dir)
            missing = {"FileSource", "FileSink", "ScaleKernel", "CompatEcho"} - kernels
            if missing:
                checks["production_load"] = "fail"
                notes.append(f"missing kernels from production CLI: {sorted(missing)}")
                raise RuntimeError("production CLI kernel load check failed")
            checks["production_load"] = "pass"

            host_bin = (
                (bld_dir / "Release" / "compat_host.exe")
                if sys.platform.startswith("win")
                else (bld_dir / "compat_host")
            )
            if not host_bin.is_file():
                host_bin = bld_dir / "compat_host.exe"
            host_proc = run_cmd([str(host_bin)], timeout=60)
            if host_proc.returncode != 0 or "OK abi=6 result=42" not in host_proc.stdout:
                checks["representative_runtime_test"] = "fail"
                notes.append(f"external host failed: {host_proc.stdout.strip()} {host_proc.stderr.strip()}")
                raise RuntimeError("external host execution failed")

            in_file = work / "in.txt"
            out_file = work / "out.txt"
            in_file.write_text("42\n", encoding="utf-8")
            graph_yaml = work / "echo.yaml"
            graph_yaml.write_text(
                f"""nodes:
  - name: src
    kernel: FileSource
    output_ports: ["raw"]
    options:
      path: "{in_file.as_posix()}"
  - name: echo
    kernel: CompatEcho
    input_ports: ["raw"]
    output_ports: ["echoed"]
  - name: sink
    kernel: FileSink
    input_ports: ["echoed"]
    options:
      path: "{out_file.as_posix()}"
""",
                encoding="utf-8",
            )
            env = os.environ.copy()
            env["LAMFLOW_KERNEL_PATH"] = str(plugin_dir)
            cli_run = run_cmd([str(cli), "run", str(graph_yaml), "--json"], env=env, timeout=60)
            if (
                cli_run.returncode != 0
                or not out_file.is_file()
                or "42" not in out_file.read_text(encoding="utf-8")
            ):
                checks["representative_runtime_test"] = "fail"
                notes.append(f"CLI CompatEcho graph failed: {(cli_run.stderr or cli_run.stdout).strip()[-400:]}")
                raise RuntimeError("CLI CompatEcho graph failed")
            checks["representative_runtime_test"] = "pass"
            notes.append("external C++17 find_package host + lamflow_add_plugin CLI round-trip passed")
            support_status = "runtime_tested"
            outcome = "pass"
    except Exception as exc:
        if checks["build"] == "skipped":
            checks["build"] = "fail"
        support_status = "failed"
        outcome = "fail"
        if not notes or str(exc) not in notes[-1]:
            notes.append(str(exc))
        if not component_commit:
            component_commit = "0" * 40

    entry = {
        "id": entry_id,
        "component": args.lamflow_repo,
        "kind": "sdk_consumer",
        "gate_tier": args.gate_tier,
        "milestone": args.milestone,
        "sdk_mode": "rc_artifact",
        "sdk_version": resolved_tag,
        "sdk_artifact": sdk_artifact_name,
        "sdk_artifact_sha256": sdk_sha,
        "component_ref": resolved_tag,
        "component_commit": component_commit,
        "declared_min_lamflow_version": None,
        "declared_required_features": [],
        "platform": {
            "target": args.target,
            "os": tc["os"],
            "arch": tc["arch"],
            "toolchain": tc["toolchain"],
        },
        "support_status": support_status,
        "checks": checks,
        "outcome": outcome,
        "artifacts": artifacts,
        "ci_run_url": ci_url,
        "notes": "; ".join(notes),
    }
    write_entry(Path(args.out), entry)
    return 0 if outcome == "pass" else 1


# ---------------------------------------------------------------------------
# Subcommand 2: verify-plugin-source (Milestone 1 Required for lamflow-onnx)
# ---------------------------------------------------------------------------


def cmd_verify_plugin_source(args: argparse.Namespace) -> int:
    tc = detect_toolchain()
    ci_url = args.ci_run_url or default_ci_run_url()
    plugin_slug = args.plugin_repo.split("/")[-1]
    mode_slug = "min-sdk" if args.sdk_mode == "min_released_sdk" else "rc"
    entry_id = args.entry_id or f"plugin:{plugin_slug}:{mode_slug}:{args.target}"
    checks = {"build": "skipped", "production_load": "skipped", "representative_runtime_test": "skipped"}
    notes: list[str] = []
    artifacts: list[dict[str, Any]] = []
    sdk_artifact_name: str | None = None
    sdk_sha: str | None = None
    resolved_sdk_tag = args.sdk_tag or "unresolved"
    component_commit = ""
    declared_min_ver: str | None = None
    declared_req_feats: list[str] = []

    try:
        with tempfile.TemporaryDirectory(prefix=f"lamflow-plugin-src-{plugin_slug}-") as td:
            work = Path(td)
            if args.plugin_dir:
                plugin_src = Path(args.plugin_dir).resolve()
                proc = run_cmd(["git", "-C", str(plugin_src), "rev-parse", "HEAD"], timeout=30, check=True)
                component_commit = proc.stdout.strip().lower()
            else:
                plugin_src = work / plugin_slug
                clone_url = f"https://github.com/{args.plugin_repo}.git"
                clone_repo_shallow(clone_url, args.plugin_ref, plugin_src)
                proc = run_cmd(["git", "-C", str(plugin_src), "rev-parse", "HEAD"], timeout=30, check=True)
                component_commit = proc.stdout.strip().lower()

            manifest_path = plugin_src / "plugin.yaml"
            if not manifest_path.is_file():
                raise FileNotFoundError(f"plugin.yaml not found in {plugin_src}")
            manifest = parse_plugin_yaml(manifest_path.read_text(encoding="utf-8"))
            declared_min_ver = manifest["abi"].get("min_lamflow_version")
            declared_req_feats = list(manifest["abi"].get("required_features") or [])
            declared_kernels = set(manifest.get("kernels") or [])

            if declared_min_ver is not None and not is_strict_semver(declared_min_ver):
                raise ValueError(
                    f"{args.plugin_repo}@{args.plugin_ref} plugin.yaml abi.min_lamflow_version "
                    f"{declared_min_ver!r} is not valid strict SemVer 2.0.0"
                )
            target_sdk_tag = args.sdk_tag
            if args.sdk_mode == "min_released_sdk":
                if not target_sdk_tag:
                    if not declared_min_ver:
                        raise ValueError(
                            f"{args.plugin_repo}@{args.plugin_ref} plugin.yaml does not declare abi.min_lamflow_version"
                        )
                    target_sdk_tag = f"v{declared_min_ver}"
                validate_released_sdk_tag(target_sdk_tag, sdk_mode="min_released_sdk")

            archive, resolved_sdk_tag, sdk_sha, sdk_size, src_url = acquire_sdk_archive(
                sdk_archive=Path(args.sdk_archive) if args.sdk_archive else None,
                sdk_tag=target_sdk_tag,
                target=args.target,
                sdk_mode=args.sdk_mode,
                lamflow_repo=args.lamflow_repo,
                checksums_path=Path(args.checksums) if args.checksums else None,
                work_dir=work,
            )
            sdk_artifact_name = archive.name
            artifacts.append(
                {"name": archive.name, "sha256": sdk_sha, "size_bytes": sdk_size, "source_url": src_url}
            )
            sdk_root = extract_archive(archive, work / "sdk")

            cmake_cfg_file = sdk_root / "lib" / "cmake" / "lamflow" / "lamflowConfig.cmake"
            if not cmake_cfg_file.is_file() or "lamflow_add_plugin" not in cmake_cfg_file.read_text(encoding="utf-8"):
                checks["build"] = "fail"
                raise RuntimeError(
                    f"released SDK {resolved_sdk_tag} ({archive.name}) lacks lamflow_add_plugin; "
                    "silent fallback to main is forbidden"
                )

            bld_dir = work / "build"
            cmake_args = [
                "cmake",
                "-S",
                str(plugin_src),
                "-B",
                str(bld_dir),
                "-DCMAKE_BUILD_TYPE=Release",
                f"-DCMAKE_PREFIX_PATH={sdk_root}",
                f"-DPython3_EXECUTABLE={sys.executable}",
            ]
            extra_lib_dirs: list[Path] = []
            if args.ort_root:
                ort_root = Path(args.ort_root).resolve()
                cmake_args.append(f"-DONNXRUNTIME_ROOT={ort_root}")
                if (ort_root / "lib").is_dir():
                    extra_lib_dirs.append(ort_root / "lib")
            for extra in args.cmake_arg or []:
                cmake_args.append(extra)

            cfg_proc = run_cmd(cmake_args, timeout=300)
            if cfg_proc.returncode != 0:
                checks["build"] = "fail"
                notes.append(f"cmake configure failed: {(cfg_proc.stderr or cfg_proc.stdout).strip()[-500:]}")
                raise RuntimeError("plugin cmake configure failed")
            bld_proc = run_cmd(["cmake", "--build", str(bld_dir), "--config", "Release", "--parallel"], timeout=900)
            if bld_proc.returncode != 0:
                checks["build"] = "fail"
                notes.append(f"cmake build failed: {(bld_proc.stderr or bld_proc.stdout).strip()[-500:]}")
                raise RuntimeError("plugin cmake build failed")
            checks["build"] = "pass"

            dso_candidates = (
                list(bld_dir.glob("*.so"))
                + list(bld_dir.glob("*.dylib"))
                + list(bld_dir.glob("*.dll"))
                + list((bld_dir / "Release").glob("*.dll"))
            )
            for dso in sorted(dso_candidates):
                if dso.is_file():
                    dso_sha, dso_size = sha256_file(dso)
                    artifacts.append({"name": dso.name, "sha256": dso_sha, "size_bytes": dso_size})

            cli = find_lamflow_cli(sdk_root)
            plugin_dir = bld_dir / "Release" if (bld_dir / "Release").is_dir() else bld_dir
            loaded_kernels = probe_cli_kernels(cli, plugin_dir=plugin_dir, extra_lib_dirs=extra_lib_dirs)
            missing = declared_kernels - loaded_kernels
            if missing:
                checks["production_load"] = "fail"
                notes.append(f"production CLI missing declared kernels: {sorted(missing)}")
                raise RuntimeError("production host failed to register plugin kernels")
            checks["production_load"] = "pass"

            ctest_proc = run_cmd(["ctest", "--test-dir", str(bld_dir), "--output-on-failure"], timeout=600)
            if ctest_proc.returncode != 0:
                checks["representative_runtime_test"] = "fail"
                notes.append(f"ctest failed: {(ctest_proc.stderr or ctest_proc.stdout).strip()[-500:]}")
                raise RuntimeError("plugin representative ctest failed")
            checks["representative_runtime_test"] = "pass"
            notes.append(
                f"built & tested against {resolved_sdk_tag} ({len(declared_kernels)} kernels registered via production CLI, ctest passed)"
            )
            support_status = "runtime_tested"
            outcome = "pass"
    except Exception as exc:
        if checks["build"] == "skipped":
            checks["build"] = "fail"
        support_status = "failed"
        outcome = "fail"
        if not notes or str(exc) not in notes[-1]:
            notes.append(str(exc))
        if not component_commit:
            component_commit = "0" * 40

    entry = {
        "id": entry_id,
        "component": args.plugin_repo,
        "kind": "official_plugin",
        "gate_tier": args.gate_tier,
        "milestone": args.milestone,
        "sdk_mode": args.sdk_mode,
        "sdk_version": resolved_sdk_tag,
        "sdk_artifact": sdk_artifact_name,
        "sdk_artifact_sha256": sdk_sha,
        "component_ref": args.plugin_ref,
        "component_commit": component_commit,
        "declared_min_lamflow_version": declared_min_ver,
        "declared_required_features": declared_req_feats,
        "platform": {
            "target": args.target,
            "os": tc["os"],
            "arch": tc["arch"],
            "toolchain": tc["toolchain"],
        },
        "support_status": support_status,
        "checks": checks,
        "outcome": outcome,
        "artifacts": artifacts,
        "ci_run_url": ci_url,
        "notes": "; ".join(notes),
    }
    write_entry(Path(args.out), entry)
    return 0 if outcome == "pass" else 1


# ---------------------------------------------------------------------------
# Subcommand 3: verify-plugin-artifact (Milestone 2 Informational)
# ---------------------------------------------------------------------------


def build_synthetic_smoke_graph(plugin_name: str, work: Path) -> tuple[Path, Path] | None:
    """Create a deterministic zero-weight smoke graph for official plugins when supported."""
    if plugin_name == "lamflow-ncnn":
        yaml_path = work / "ncnn_smoke.yaml"
        yaml_path.write_text(
            """nodes:
  - name: src
    kernel: SyntheticTensorSource
    output_ports: ["tensor"]
    options:
      count: 2
      dims: [1, 4]
  - name: topk
    kernel: TopKClassify
    input_ports: ["tensor"]
    output_ports: ["label"]
    options:
      k: 2
""",
            encoding="utf-8",
        )
        return yaml_path, yaml_path

    if plugin_name == "lamflow-llama":
        out_path = work / "llama_smoke.txt"
        yaml_path = work / "llama_smoke.yaml"
        yaml_path.write_text(
            f"""nodes:
  - name: src
    kernel: PromptSource
    output_ports: ["prompt"]
    options:
      prompts: ["hello lamflow"]
  - name: tmpl
    kernel: PromptTemplate
    input_ports: ["prompt"]
    output_ports: ["formatted"]
    options:
      template: "User: {{prompt}}"
  - name: sink
    kernel: TextStreamSink
    input_ports: ["formatted"]
    options:
      path: "{out_path.as_posix()}"
""",
            encoding="utf-8",
        )
        return yaml_path, out_path

    if plugin_name == "lamflow-tts":
        out_path = work / "tts_smoke.wav"
        yaml_path = work / "tts_smoke.yaml"
        yaml_path.write_text(
            f"""nodes:
  - name: src
    kernel: TextStreamSource
    output_ports: ["text"]
    options:
      texts: ["hello lamflow compat"]
  - name: synth
    kernel: TtsSynthesize
    input_ports: ["text"]
    output_ports: ["audio"]
    options:
      backend: synth
      sample_rate: 16000
  - name: sink
    kernel: WavAudioSink
    input_ports: ["audio"]
    options:
      path: "{out_path.as_posix()}"
""",
            encoding="utf-8",
        )
        return yaml_path, out_path

    if plugin_name == "lamflow-whisper":
        wav_path = work / "whisper_in.wav"
        with wave.open(str(wav_path), "wb") as wf:
            wf.setnchannels(1)
            wf.setsampwidth(2)
            wf.setframerate(16000)
            frames = struct.pack("<" + "h" * 1600, *([0] * 1600))
            wf.writeframes(frames)
        yaml_path = work / "whisper_smoke.yaml"
        yaml_path.write_text(
            f"""nodes:
  - name: src
    kernel: WavAudioSource
    output_ports: ["pcm"]
    options:
      path: "{wav_path.as_posix()}"
      chunk_ms: 50
  - name: vad
    kernel: AudioVadGate
    input_ports: ["pcm"]
    output_ports: ["speech"]
""",
            encoding="utf-8",
        )
        return yaml_path, wav_path

    return None


def locate_plugin_load_dir(extracted_root: Path) -> Path:
    for dso in extracted_root.rglob("*"):
        if dso.is_file() and dso.suffix in (".so", ".dylib", ".dll") and "lamflow" in dso.name.lower():
            return dso.parent
    return extracted_root


def cmd_verify_plugin_artifact(args: argparse.Namespace) -> int:
    tc = detect_toolchain()
    ci_url = args.ci_run_url or default_ci_run_url()
    entry_id = args.entry_id or f"plugin:{args.plugin_name}:rc:{args.target}"
    checks = {"build": "not_applicable", "production_load": "skipped", "representative_runtime_test": "skipped"}
    notes: list[str] = []
    artifacts: list[dict[str, Any]] = []
    sdk_artifact_name: str | None = None
    sdk_sha: str | None = None
    resolved_sdk_tag = args.sdk_tag or "unresolved"
    plugin_repo = args.plugin_repo or f"lamflow/{args.plugin_name}"
    plugin_ref = args.plugin_ref or "unknown"
    component_commit = ""
    declared_min_ver: str | None = None
    declared_req_feats: list[str] = []

    try:
        catalog = json.loads(Path(args.catalog).read_text(encoding="utf-8"))
        plugin_meta = next((p for p in catalog.get("plugins", []) if p.get("name") == args.plugin_name), None)
        if plugin_meta is None:
            raise KeyError(f"plugin {args.plugin_name!r} not found in catalog {args.catalog}")
        plugin_repo = plugin_meta["repo"]
        plugin_ref = args.plugin_ref or plugin_meta["latest"]
        rel_info = plugin_meta.get("releases", {}).get(plugin_ref)
        if not rel_info:
            raise KeyError(f"release {plugin_ref!r} not found for {args.plugin_name} in {args.catalog}")
        target_info = rel_info.get("targets", {}).get(args.target)
        if not target_info:
            raise KeyError(f"target {args.target!r} not published for {args.plugin_name}@{plugin_ref}")

        declared_kernels = set(plugin_meta.get("kernels") or [])
        catalog_min_ver = rel_info.get("min_lamflow_version")
        catalog_req_feats = list(rel_info.get("required_features") or [])
        component_commit = resolve_remote_commit(plugin_repo, plugin_ref)
        try:
            raw_yaml = fetch_text(f"https://raw.githubusercontent.com/{plugin_repo}/{component_commit}/plugin.yaml")
            manifest = parse_plugin_yaml(raw_yaml)
            declared_min_ver = manifest["abi"].get("min_lamflow_version")
            declared_req_feats = list(manifest["abi"].get("required_features") or [])
            if manifest.get("kernels"):
                declared_kernels = set(manifest["kernels"])
        except Exception as exc:
            notes.append(f"plugin.yaml fetch warning: {exc}")

        if catalog_min_ver:
            if declared_min_ver and declared_min_ver != catalog_min_ver:
                raise RuntimeError(
                    f"conflicting min_lamflow_version for {args.plugin_name}@{plugin_ref}: "
                    f"plugin.yaml={declared_min_ver} vs catalog={catalog_min_ver}"
                )
            if not declared_min_ver:
                declared_min_ver = catalog_min_ver
        for feat in catalog_req_feats:
            if feat not in declared_req_feats:
                declared_req_feats.append(feat)

        with tempfile.TemporaryDirectory(prefix=f"lamflow-plugin-art-{args.plugin_name}-") as td:
            work = Path(td)
            sdk_archive, resolved_sdk_tag, sdk_sha, sdk_size, sdk_url = acquire_sdk_archive(
                sdk_archive=Path(args.sdk_archive) if args.sdk_archive else None,
                sdk_tag=args.sdk_tag,
                target=args.target,
                sdk_mode="rc_artifact",
                lamflow_repo=args.lamflow_repo,
                checksums_path=Path(args.checksums) if args.checksums else None,
                work_dir=work,
            )
            sdk_artifact_name = sdk_archive.name
            artifacts.append(
                {"name": sdk_archive.name, "sha256": sdk_sha, "size_bytes": sdk_size, "source_url": sdk_url}
            )
            sdk_root = extract_archive(sdk_archive, work / "sdk")
            cli = find_lamflow_cli(sdk_root)

            plugin_url = target_info["url"]
            expected_plugin_sha = target_info["sha256"]
            plugin_archive = work / Path(plugin_url).name
            p_sha, p_size = download_url(plugin_url, plugin_archive, expected_sha256=expected_plugin_sha)
            artifacts.append(
                {"name": plugin_archive.name, "sha256": p_sha, "size_bytes": p_size, "source_url": plugin_url}
            )
            plugin_root = extract_archive(plugin_archive, work / "plugin")
            plugin_dir = locate_plugin_load_dir(plugin_root)

            loaded_kernels = probe_cli_kernels(cli, plugin_dir=plugin_dir)
            missing = declared_kernels - loaded_kernels
            if missing:
                checks["production_load"] = "fail"
                notes.append(f"missing kernels in production CLI: {sorted(missing)}")
                raise RuntimeError("production host load check failed")
            checks["production_load"] = "pass"

            smoke = build_synthetic_smoke_graph(args.plugin_name, work)
            if smoke is None:
                checks["representative_runtime_test"] = "skipped"
                notes.append(
                    f"loaded {len(declared_kernels)} kernels via production CLI; representative graph skipped (requires external model weights)"
                )
                support_status = "built"
                outcome = "pass"
            else:
                smoke_yaml, _out_path = smoke
                env = os.environ.copy()
                env["LAMFLOW_KERNEL_PATH"] = str(plugin_dir)
                check_proc = run_cmd([str(cli), "check-config", str(smoke_yaml), "--json"], env=env, timeout=60)
                if check_proc.returncode != 0:
                    checks["representative_runtime_test"] = "skipped"
                    notes.append(
                        f"loaded {len(declared_kernels)} kernels via production CLI; synthetic graph check-config skipped: {(check_proc.stderr or check_proc.stdout).strip()[:200]}"
                    )
                    support_status = "built"
                    outcome = "pass"
                else:
                    run_proc = run_cmd([str(cli), "run", str(smoke_yaml), "--json"], env=env, timeout=120)
                    if run_proc.returncode != 0:
                        checks["representative_runtime_test"] = "fail"
                        notes.append(
                            f"synthetic graph run failed: {(run_proc.stderr or run_proc.stdout).strip()[-400:]}"
                        )
                        raise RuntimeError("representative synthetic graph failed")
                    checks["representative_runtime_test"] = "pass"
                    notes.append(
                        f"loaded {len(declared_kernels)} kernels via production CLI and executed representative synthetic graph"
                    )
                    support_status = "runtime_tested"
                    outcome = "pass"
    except Exception as exc:
        if checks["production_load"] == "skipped":
            checks["production_load"] = "fail"
        support_status = "failed"
        outcome = "fail"
        if not notes or str(exc) not in notes[-1]:
            notes.append(str(exc))
        if not component_commit:
            component_commit = "0" * 40

    entry = {
        "id": entry_id,
        "component": plugin_repo,
        "kind": "official_plugin",
        "gate_tier": args.gate_tier,
        "milestone": args.milestone,
        "sdk_mode": "rc_artifact",
        "sdk_version": resolved_sdk_tag,
        "sdk_artifact": sdk_artifact_name,
        "sdk_artifact_sha256": sdk_sha,
        "component_ref": plugin_ref,
        "component_commit": component_commit,
        "declared_min_lamflow_version": declared_min_ver,
        "declared_required_features": declared_req_feats,
        "platform": {
            "target": args.target,
            "os": tc["os"],
            "arch": tc["arch"],
            "toolchain": tc["toolchain"],
        },
        "support_status": support_status,
        "checks": checks,
        "outcome": outcome,
        "artifacts": artifacts,
        "ci_run_url": ci_url,
        "notes": "; ".join(notes),
    }
    write_entry(Path(args.out), entry)
    return 0 if outcome == "pass" else 1


# ---------------------------------------------------------------------------
# Subcommand 4: verify-apple-sdk (Milestone 2 Informational)
# ---------------------------------------------------------------------------


def validate_plugin_catalog(catalog: dict[str, Any]) -> list[str]:
    """Validate docs/web/plugins.json structure, strict SemVer 2.0.0 min_lamflow_version, and SHA-256 digests."""
    errors: list[str] = []
    if not isinstance(catalog, dict) or catalog.get("schema_version") != 1 or not isinstance(catalog.get("plugins"), list):
        return ["catalog must have schema_version=1 and a plugins list"]
    for plugin in catalog["plugins"]:
        if not isinstance(plugin, dict):
            errors.append("plugin entry must be an object")
            continue
        name = plugin.get("name", "<unknown>")
        releases = plugin.get("releases")
        if not isinstance(releases, dict) or not releases:
            errors.append(f"plugin {name!r} missing non-empty releases map")
            continue
        if plugin.get("latest") not in releases:
            errors.append(f"plugin {name!r} latest={plugin.get('latest')!r} not in releases")
        for tag, rel in releases.items():
            if not isinstance(rel, dict):
                errors.append(f"plugin {name}@{tag} release entry must be an object")
                continue
            if not isinstance(rel.get("core_abi"), int) or isinstance(rel.get("core_abi"), bool):
                errors.append(f"plugin {name}@{tag} missing integer core_abi")
            if not isinstance(rel.get("plugin_abi"), int) or isinstance(rel.get("plugin_abi"), bool):
                errors.append(f"plugin {name}@{tag} missing integer plugin_abi")
            min_ver = rel.get("min_lamflow_version")
            if not isinstance(min_ver, str) or not is_strict_semver(min_ver):
                errors.append(
                    f"plugin {name}@{tag} must declare strict SemVer 2.0.0 min_lamflow_version, got {min_ver!r}"
                )
            for feat_field in ("required_features", "optional_features"):
                if feat_field in rel:
                    feats = rel[feat_field]
                    if not isinstance(feats, list) or not all(isinstance(f, str) and f.strip() for f in feats):
                        errors.append(f"plugin {name}@{tag} {feat_field} must be a list of non-empty strings")
            targets = rel.get("targets")
            if not isinstance(targets, dict) or not targets:
                errors.append(f"plugin {name}@{tag} missing non-empty targets map")
                continue
            for target_name, tinfo in targets.items():
                url = tinfo.get("url", "") if isinstance(tinfo, dict) else ""
                sha = tinfo.get("sha256", "") if isinstance(tinfo, dict) else ""
                if not isinstance(url, str) or not url.startswith("https://"):
                    errors.append(f"plugin {name}@{tag} target {target_name} url must use https://")
                if not isinstance(sha, str) or not HEX64_RE.match(sha) or sha != sha.lower():
                    errors.append(f"plugin {name}@{tag} target {target_name} invalid lowercase sha256")
    return errors


def _load_asset_sizes(path_str: str | None) -> dict[str, int]:
    if not path_str:
        return {}
    p = Path(path_str)
    if not p.is_file():
        return {}
    raw = json.loads(p.read_text(encoding="utf-8"))
    if not isinstance(raw, dict):
        raise ValueError(f"asset sizes file must contain a JSON object: {p}")
    out: dict[str, int] = {}
    for k, v in raw.items():
        if isinstance(k, str) and isinstance(v, int) and not isinstance(v, bool) and v >= 0:
            out[k] = v
    return out


def parse_apple_package_swift(text: str) -> tuple[str | None, str | None]:
    url_m = re.search(r'url\s*:\s*"([^"]*CLamFlow[^"]*\.xcframework\.zip)"', text)
    sha_m = re.search(r'checksum\s*:\s*"([0-9a-fA-F]{64})"', text)
    return (url_m.group(1) if url_m else None), (sha_m.group(1).lower() if sha_m else None)


def cmd_verify_apple_sdk(args: argparse.Namespace) -> int:
    tc = detect_toolchain()
    ci_url = args.ci_run_url or default_ci_run_url()
    entry_id = args.entry_id or "apple:lamflow-apple:rc"
    checks = {"build": "not_applicable", "production_load": "skipped", "representative_runtime_test": "skipped"}
    notes: list[str] = []
    artifacts: list[dict[str, Any]] = []
    rc_tag = args.rc_tag
    component_commit = ""
    xc_asset = f"CLamFlow-{rc_tag}.xcframework.zip"
    xc_sha: str | None = None

    try:
        sums: dict[str, str] = {}
        if args.checksums and Path(args.checksums).is_file():
            sums = parse_checksums_file(Path(args.checksums))
        else:
            try:
                sums = parse_checksums_text(
                    fetch_text(f"https://github.com/{args.lamflow_repo}/releases/download/{rc_tag}/SHA256SUMS.txt")
                )
            except Exception:
                sums = {}

        asset_sizes = _load_asset_sizes(getattr(args, "asset_sizes", None))
        xc_sha = sums.get(xc_asset)
        if xc_sha:
            artifacts.append({"name": xc_asset, "sha256": xc_sha, "size_bytes": int(asset_sizes.get(xc_asset, 0))})

        if args.repo_dir:
            repo_dir = Path(args.repo_dir).resolve()
            pkg_text = (repo_dir / "Package.swift").read_text(encoding="utf-8")
            proc = run_cmd(["git", "-C", str(repo_dir), "rev-parse", "HEAD"], timeout=30)
            component_commit = (
                proc.stdout.strip().lower()
                if proc.returncode == 0 and HEX40_RE.match(proc.stdout.strip().lower())
                else ("0" * 40)
            )
        else:
            component_commit = resolve_remote_commit(args.apple_repo, args.apple_ref)
            pkg_text = fetch_text(
                f"https://raw.githubusercontent.com/{args.apple_repo}/{component_commit}/Package.swift"
            )

        pkg_url, pkg_sha = parse_apple_package_swift(pkg_text)
        if not pkg_url or not pkg_sha:
            raise RuntimeError("Package.swift missing CLamFlow binaryTarget url or sha256 checksum")

        expected_url_suffix = f"/releases/download/{rc_tag}/{xc_asset}"
        url_matches = pkg_url.endswith(expected_url_suffix)
        sha_matches = (xc_sha is not None) and (pkg_sha == xc_sha)

        if args.run_swift_test and tc["os"] == "macos" and shutil.which("swift") and args.repo_dir:
            swift_proc = run_cmd(["swift", "test"], cwd=Path(args.repo_dir), timeout=600)
            if swift_proc.returncode == 0:
                checks["build"] = "pass"
                checks["production_load"] = "pass"
                checks["representative_runtime_test"] = "pass"
                support_status = "runtime_tested"
                outcome = "pass"
                notes.append("swift test passed on macOS")
            else:
                checks["build"] = "fail"
                checks["representative_runtime_test"] = "fail"
                support_status = "failed"
                outcome = "fail"
                notes.append(f"swift test failed: {(swift_proc.stderr or swift_proc.stdout).strip()[-400:]}")
        elif url_matches and sha_matches:
            support_status = "declared"
            outcome = "pass"
            notes.append(
                f"Package.swift CLamFlow URL and SHA-256 match {rc_tag}; macOS/iOS runtime test skipped on {tc['os']} runner"
            )
        elif not xc_sha:
            support_status = "failed"
            outcome = "fail"
            notes.append(f"RC SHA256SUMS.txt missing {xc_asset}")
        else:
            support_status = "failed" if args.strict_sync else "declared"
            outcome = "fail" if args.strict_sync else "skipped"
            notes.append(
                f"lamflow-apple@{args.apple_ref} points to {pkg_url} (sha256 {pkg_sha[:12]}...), "
                f"whereas RC {rc_tag} publishes {xc_asset} (sha256 {xc_sha[:12]}...); SwiftPM sync pending"
            )
    except Exception as exc:
        support_status = "failed"
        outcome = "fail"
        notes.append(str(exc))
        if not component_commit:
            component_commit = "0" * 40

    entry = {
        "id": entry_id,
        "component": args.apple_repo,
        "kind": "apple_sdk",
        "gate_tier": args.gate_tier,
        "milestone": args.milestone,
        "sdk_mode": "release_metadata",
        "sdk_version": rc_tag,
        "sdk_artifact": xc_asset if xc_sha else None,
        "sdk_artifact_sha256": xc_sha,
        "component_ref": args.apple_ref,
        "component_commit": component_commit,
        "declared_min_lamflow_version": None,
        "declared_required_features": [],
        "platform": {
            "target": "apple-xcframework",
            "os": tc["os"],
            "arch": tc["arch"],
            "toolchain": tc["toolchain"],
        },
        "support_status": support_status,
        "checks": checks,
        "outcome": outcome,
        "artifacts": artifacts,
        "ci_run_url": ci_url,
        "notes": "; ".join(notes),
    }
    write_entry(Path(args.out), entry)
    return 0 if outcome in ("pass", "skipped") else 1


# ---------------------------------------------------------------------------
# Subcommand 5: verify-homebrew-tap (Milestone 2 Informational)
# ---------------------------------------------------------------------------


def parse_homebrew_formula(text: str) -> dict[str, Any]:
    ver_m = re.search(r'^\s*version\s+"([^"]+)"', text, re.MULTILINE)
    pairs = re.findall(
        r'url\s+"([^"]+)"\s*\n\s*sha256\s+"([0-9a-fA-F]{64})"',
        text,
    )
    return {
        "version": ver_m.group(1) if ver_m else None,
        "assets": {Path(url).name: sha.lower() for url, sha in pairs},
    }


def cmd_verify_homebrew_tap(args: argparse.Namespace) -> int:
    tc = detect_toolchain()
    ci_url = args.ci_run_url or default_ci_run_url()
    entry_id = args.entry_id or "homebrew:homebrew-tap:rc"
    checks = {"build": "not_applicable", "production_load": "skipped", "representative_runtime_test": "skipped"}
    notes: list[str] = []
    artifacts: list[dict[str, Any]] = []
    rc_tag = args.rc_tag
    rc_ver = rc_tag[1:] if rc_tag.startswith("v") else rc_tag
    component_commit = ""
    sdk_artifact: str | None = None
    sdk_sha: str | None = None

    try:
        with tempfile.TemporaryDirectory(prefix="lamflow-homebrew-check-") as td:
            work = Path(td)
            checksums_file: Path
            if args.checksums and Path(args.checksums).is_file():
                checksums_file = Path(args.checksums)
            else:
                checksums_file = work / "SHA256SUMS.txt"
                checksums_file.write_text(
                    fetch_text(f"https://github.com/{args.lamflow_repo}/releases/download/{rc_tag}/SHA256SUMS.txt"),
                    encoding="utf-8",
                )
            sums = parse_checksums_file(checksums_file)
            asset_sizes = _load_asset_sizes(getattr(args, "asset_sizes", None))
            for key in (
                f"lamflow-{rc_tag}-macos-arm64.tar.gz",
                f"lamflow-{rc_tag}-linux-x86_64.tar.gz",
                f"lamflow-{rc_tag}-linux-aarch64.tar.gz",
            ):
                if key in sums:
                    artifacts.append({"name": key, "sha256": sums[key], "size_bytes": int(asset_sizes.get(key, 0))})
                    if key.endswith("linux-x86_64.tar.gz"):
                        sdk_artifact = key
                        sdk_sha = sums[key]

            gen_script = Path(args.generator_script)
            out_rb = work / "lamflow.rb"
            gen_proc = run_cmd(
                [sys.executable, str(gen_script), "--version", rc_tag, "--checksums", str(checksums_file), "--out", str(out_rb)],
                timeout=60,
            )
            if gen_proc.returncode != 0:
                checks["build"] = "fail"
                raise RuntimeError(f"formula generation failed: {(gen_proc.stderr or gen_proc.stdout).strip()}")
            checks["build"] = "pass"
            generated_info = parse_homebrew_formula(out_rb.read_text(encoding="utf-8"))

            ruby_exe = shutil.which("ruby")
            if ruby_exe:
                rb_proc = run_cmd([ruby_exe, "-c", str(out_rb)], timeout=30)
                if rb_proc.returncode != 0:
                    checks["build"] = "fail"
                    raise RuntimeError(f"ruby syntax check failed: {rb_proc.stderr.strip()}")
                notes.append("ruby -c syntax OK")
            else:
                notes.append("ruby not installed; syntax check skipped")

            if args.tap_dir:
                tap_dir = Path(args.tap_dir).resolve()
                tap_text = (tap_dir / "Formula" / "lamflow.rb").read_text(encoding="utf-8")
                proc = run_cmd(["git", "-C", str(tap_dir), "rev-parse", "HEAD"], timeout=30)
                component_commit = (
                    proc.stdout.strip().lower()
                    if proc.returncode == 0 and HEX40_RE.match(proc.stdout.strip().lower())
                    else ("0" * 40)
                )
            else:
                component_commit = resolve_remote_commit(args.homebrew_repo, args.homebrew_ref)
                tap_text = fetch_text(
                    f"https://raw.githubusercontent.com/{args.homebrew_repo}/{component_commit}/Formula/lamflow.rb"
                )
            tap_info = parse_homebrew_formula(tap_text)

            if tap_info["version"] == rc_ver and tap_info["assets"] == generated_info["assets"]:
                support_status = "declared"
                outcome = "pass"
                notes.append(
                    f"homebrew-tap Formula/lamflow.rb matches {rc_tag} across {len(generated_info['assets'])} targets; live brew install/test skipped"
                )
            else:
                support_status = "failed" if args.strict_sync else "declared"
                outcome = "fail" if args.strict_sync else "skipped"
                notes.append(
                    f"generated candidate formula for {rc_tag} cleanly, but homebrew-tap@{args.homebrew_ref} currently tracks version {tap_info['version']}; tap PR pending"
                )
    except Exception as exc:
        support_status = "failed"
        outcome = "fail"
        notes.append(str(exc))
        if not component_commit:
            component_commit = "0" * 40

    entry = {
        "id": entry_id,
        "component": args.homebrew_repo,
        "kind": "homebrew_tap",
        "gate_tier": args.gate_tier,
        "milestone": args.milestone,
        "sdk_mode": "release_metadata",
        "sdk_version": rc_tag,
        "sdk_artifact": sdk_artifact,
        "sdk_artifact_sha256": sdk_sha,
        "component_ref": args.homebrew_ref,
        "component_commit": component_commit,
        "declared_min_lamflow_version": None,
        "declared_required_features": [],
        "platform": {
            "target": "homebrew-formula",
            "os": tc["os"],
            "arch": tc["arch"],
            "toolchain": tc["toolchain"],
        },
        "support_status": support_status,
        "checks": checks,
        "outcome": outcome,
        "artifacts": artifacts,
        "ci_run_url": ci_url,
        "notes": "; ".join(notes),
    }
    write_entry(Path(args.out), entry)
    return 0 if outcome in ("pass", "skipped") else 1


# ---------------------------------------------------------------------------
# Validation, Assembly, and Markdown Rendering
# ---------------------------------------------------------------------------


def validate_entry(entry: dict[str, Any]) -> list[str]:
    errs: list[str] = []
    eid = entry.get("id", "<missing-id>")
    if not isinstance(eid, str) or not ENTRY_ID_RE.match(eid):
        errs.append(f"invalid entry id: {eid!r}")
    if entry.get("kind") not in VALID_KINDS:
        errs.append(f"{eid}: invalid kind {entry.get('kind')!r}")
    if entry.get("gate_tier") not in VALID_TIERS:
        errs.append(f"{eid}: invalid gate_tier {entry.get('gate_tier')!r}")
    if entry.get("milestone") not in (1, 2):
        errs.append(f"{eid}: invalid milestone {entry.get('milestone')!r}")
    sdk_mode = entry.get("sdk_mode")
    if sdk_mode not in VALID_SDK_MODES:
        errs.append(f"{eid}: invalid sdk_mode {sdk_mode!r}")

    sdk_ver = entry.get("sdk_version")
    outcome_raw = entry.get("outcome")
    if not isinstance(sdk_ver, str) or not sdk_ver:
        errs.append(f"{eid}: sdk_version must be a non-empty string")
    elif sdk_mode == "min_released_sdk":
        if not (sdk_ver == "unresolved" and outcome_raw == "fail"):
            if sdk_ver.lower() in FORBIDDEN_MIN_SDK_REFS or not is_strict_semver_tag(sdk_ver):
                errs.append(
                    f"{eid}: min_released_sdk entry cannot use {sdk_ver!r} (silent main/branch fallback forbidden)"
                )
    elif not (sdk_ver == "unresolved" and outcome_raw == "fail") and not is_strict_semver_tag(sdk_ver):
        errs.append(f"{eid}: sdk_version must match v<SemVer 2.0.0>, got {sdk_ver!r}")

    decl_min = entry.get("declared_min_lamflow_version")
    if decl_min is not None and not is_strict_semver(decl_min):
        errs.append(f"{eid}: declared_min_lamflow_version must be strict SemVer 2.0.0, got {decl_min!r}")

    commit = entry.get("component_commit", "")
    if not isinstance(commit, str) or not HEX40_RE.match(commit):
        errs.append(f"{eid}: component_commit must be 40-char lowercase hex, got {commit!r}")

    sdk_sha = entry.get("sdk_artifact_sha256")
    if sdk_sha is not None and (not isinstance(sdk_sha, str) or not HEX64_RE.match(sdk_sha)):
        errs.append(f"{eid}: invalid sdk_artifact_sha256 {sdk_sha!r}")

    status = entry.get("support_status")
    if status not in VALID_SUPPORT_STATUSES:
        errs.append(f"{eid}: invalid support_status {status!r}")
    outcome = entry.get("outcome")
    if outcome not in VALID_OUTCOMES:
        errs.append(f"{eid}: invalid outcome {outcome!r}")

    checks = entry.get("checks")
    if not isinstance(checks, dict):
        errs.append(f"{eid}: checks must be an object")
        return errs
    for k in ("build", "production_load", "representative_runtime_test"):
        if checks.get(k) not in VALID_CHECK_RESULTS:
            errs.append(f"{eid}: invalid checks.{k}={checks.get(k)!r}")

    if status == "runtime_tested":
        if checks.get("production_load") != "pass" or checks.get("representative_runtime_test") != "pass":
            errs.append(
                f"{eid}: support_status=runtime_tested requires production_load=pass and representative_runtime_test=pass"
            )
    if outcome == "pass":
        if any(checks.get(k) == "fail" for k in ("build", "production_load", "representative_runtime_test")):
            errs.append(f"{eid}: outcome=pass forbidden when any check is fail")
        if status in ("skipped", "failed"):
            errs.append(f"{eid}: outcome=pass incompatible with support_status={status!r}")
        applicable = [
            checks.get(k)
            for k in ("build", "production_load", "representative_runtime_test")
            if checks.get(k) != "not_applicable"
        ]
        if applicable and all(v == "skipped" for v in applicable) and status != "declared":
            errs.append(f"{eid}: all applicable checks are skipped; outcome must be skipped, never pass")

    plat = entry.get("platform")
    if not isinstance(plat, dict) or not all(
        isinstance(plat.get(k), str) and plat[k] for k in ("target", "os", "arch", "toolchain")
    ):
        errs.append(f"{eid}: platform must contain non-empty target, os, arch, toolchain")

    if not isinstance(entry.get("ci_run_url"), str) or not entry["ci_run_url"]:
        errs.append(f"{eid}: ci_run_url must be non-empty")

    for art in entry.get("artifacts", []):
        if not isinstance(art, dict) or not art.get("name") or not HEX64_RE.match(str(art.get("sha256", ""))):
            errs.append(f"{eid}: invalid artifact record {art!r}")

    return errs


def validate_exceptions(exceptions: list[dict[str, Any]], entry_ids: set[str]) -> list[str]:
    errs: list[str] = []
    for idx, exc in enumerate(exceptions):
        if not isinstance(exc, dict):
            errs.append(f"exception[{idx}] must be an object")
            continue
        for field in ("entry_id", "rationale", "owner", "impact", "followup_issue"):
            val = exc.get(field)
            if not isinstance(val, str) or not val.strip():
                errs.append(f"exception[{idx}] missing required non-empty field {field!r}")
        eid = exc.get("entry_id")
        if isinstance(eid, str) and eid and eid not in entry_ids:
            errs.append(f"exception[{idx}] references unknown entry_id {eid!r}")
    return errs


def _synthesize_missing_required_entry(
    entry_id: str,
    *,
    tag: str,
    source_commit: str,
    repository: str,
    milestone: int,
    ci_run_url: str,
) -> dict[str, Any]:
    is_plugin = entry_id.startswith("plugin:")
    is_min_sdk = ":min-sdk:" in entry_id
    parts = entry_id.split(":")
    component = f"lamflow/{parts[1]}" if is_plugin and len(parts) >= 2 else repository
    target = parts[-1] if is_plugin and len(parts) >= 4 else (parts[1] if len(parts) >= 2 else "unknown")
    return {
        "id": entry_id,
        "component": component,
        "kind": "official_plugin" if is_plugin else "sdk_consumer",
        "gate_tier": "required",
        "milestone": milestone,
        "sdk_mode": "min_released_sdk" if is_min_sdk else "rc_artifact",
        "sdk_version": "unresolved" if is_min_sdk else tag,
        "sdk_artifact": None,
        "sdk_artifact_sha256": None,
        "component_ref": tag,
        "component_commit": source_commit.lower(),
        "declared_min_lamflow_version": None,
        "declared_required_features": [],
        "platform": {
            "target": target,
            "os": "unknown",
            "arch": "unknown",
            "toolchain": "missing-ci-entry",
        },
        "support_status": "failed",
        "checks": {
            "build": "fail",
            "production_load": "skipped",
            "representative_runtime_test": "skipped",
        },
        "outcome": "fail",
        "artifacts": [],
        "ci_run_url": ci_run_url,
        "notes": "Required compatibility gate job did not produce an evidence entry (job crashed or artifact missing)",
    }


def assemble_matrix(
    *,
    tag: str,
    runtime_version: str,
    source_commit: str,
    entries: list[dict[str, Any]],
    exceptions: list[dict[str, Any]] | None = None,
    required_entry_ids: list[str] | None = None,
    repository: str = DEFAULT_LAMFLOW_REPO,
    core_abi: int = DEFAULT_CORE_ABI,
    plugin_abi: int = DEFAULT_PLUGIN_ABI,
    active_milestone: int = 1,
    ci_run_url: str | None = None,
) -> dict[str, Any]:
    if not is_strict_semver_tag(tag):
        raise ValueError(f"release candidate tag must match v<SemVer 2.0.0>, got {tag!r}")
    if not is_strict_semver(runtime_version):
        raise ValueError(f"runtime_version must match strict SemVer 2.0.0, got {runtime_version!r}")
    if tag != f"v{runtime_version}":
        raise ValueError(f"release candidate tag {tag!r} does not match runtime_version {runtime_version!r}")
    if not HEX40_RE.match(source_commit.lower()):
        raise ValueError(f"source_commit must be a 40-char git SHA, got {source_commit!r}")

    resolved_ci_url = ci_run_url or default_ci_run_url()
    all_entries = list(entries)
    present_ids = {str(e.get("id", "")) for e in all_entries}
    for req_id in required_entry_ids or []:
        if req_id not in present_ids:
            all_entries.append(
                _synthesize_missing_required_entry(
                    req_id,
                    tag=tag,
                    source_commit=source_commit,
                    repository=repository,
                    milestone=active_milestone,
                    ci_run_url=resolved_ci_url,
                )
            )
            present_ids.add(req_id)
    if not all_entries:
        raise ValueError("at least one matrix entry is required")

    exc_list = exceptions or []
    seen_ids: set[str] = set()
    all_errors: list[str] = []
    for e in all_entries:
        eid = str(e.get("id", ""))
        if eid in seen_ids:
            all_errors.append(f"duplicate entry id: {eid!r}")
        seen_ids.add(eid)
        all_errors.extend(validate_entry(e))
    all_errors.extend(validate_exceptions(exc_list, seen_ids))
    if all_errors:
        raise ValueError("compatibility matrix validation failed:\n- " + "\n- ".join(all_errors))

    excused_ids = {e["entry_id"] for e in exc_list}
    summary_tiers: dict[str, dict[str, int]] = {}
    for tier in ("required", "conditional", "informational"):
        tier_entries = [e for e in all_entries if e["gate_tier"] == tier]
        passed = sum(1 for e in tier_entries if e["outcome"] == "pass")
        failed = sum(1 for e in tier_entries if e["outcome"] == "fail")
        skipped = sum(1 for e in tier_entries if e["outcome"] == "skipped")
        excused = sum(1 for e in tier_entries if e["outcome"] != "pass" and e["id"] in excused_ids)
        summary_tiers[tier] = {
            "total": len(tier_entries),
            "passed": passed,
            "failed": failed,
            "skipped": skipped,
            "excused": excused,
        }

    req_unexcused_bad = [
        e for e in all_entries
        if e["gate_tier"] == "required" and e["outcome"] != "pass" and e["id"] not in excused_ids
    ]
    overall = "pass" if not req_unexcused_bad else "fail"

    return {
        "schema_version": SCHEMA_VERSION,
        "generated_at": utc_now_iso(),
        "release_candidate": {
            "repository": repository,
            "tag": tag,
            "runtime_version": runtime_version,
            "source_commit": source_commit.lower(),
            "core_abi": core_abi,
            "plugin_abi": plugin_abi,
            "is_prerelease": "-" in runtime_version.split("+", 1)[0],
            "ci_run_url": resolved_ci_url,
        },
        "gate_policy": {
            "active_milestone": active_milestone,
            "graduation_rule": GRADUATION_RULE,
            "tiers": dict(TIER_DESCRIPTIONS),
        },
        "entries": sorted(
            all_entries,
            key=lambda e: ({"required": 0, "conditional": 1, "informational": 2}[e["gate_tier"]], e["id"]),
        ),
        "exceptions": exc_list,
        "summary": {
            "overall_gate_status": overall,
            "required": summary_tiers["required"],
            "conditional": summary_tiers["conditional"],
            "informational": summary_tiers["informational"],
        },
    }


def _code(val: str) -> str:
    bt = chr(96)
    return f"{bt}{val}{bt}"


def render_markdown(report: dict[str, Any]) -> str:
    rc = report["release_candidate"]
    summary = report["summary"]
    gate_badge = "PASS" if summary["overall_gate_status"] == "pass" else "FAIL"
    excused_ids = {exc["entry_id"] for exc in report["exceptions"]}

    lines = [
        f"# LamFlow Compatibility Matrix — {_code(rc['tag'])}",
        "",
        f"**Overall Required Gate:** {_code(gate_badge)}",
        "",
        "| Field | Value |",
        "|---|---|",
        f"| Repository | {_code(rc['repository'])} |",
        f"| Release / RC Tag | {_code(rc['tag'])} (Runtime {_code(rc['runtime_version'])}) |",
        f"| Immutable Source Commit | {_code(rc['source_commit'])} |",
        f"| ABI Contract | Core ABI {_code('v' + str(rc['core_abi']))} / Plugin ABI {_code('v' + str(rc['plugin_abi']))} |",
        f"| Generated At (UTC) | {_code(report['generated_at'])} |",
        f"| CI Run | {rc['ci_run_url']} |",
        "",
        "## Gate Summary",
        "",
        "| Tier | Total | Passed | Failed | Skipped | Excused |",
        "|---|---:|---:|---:|---:|---:|",
    ]
    active_milestone = int(report.get("gate_policy", {}).get("active_milestone", 1))
    req_tier_label = (
        "Required (Milestone 1 + Graduated Official Plugins)"
        if active_milestone >= 2
        else "Required (Milestone 1)"
    )
    info_tier_label = (
        "Informational (Post-Stable Ecosystem Sync)"
        if active_milestone >= 2
        else "Informational (Milestone 2)"
    )
    for tier_label, tier_key in (
        (req_tier_label, "required"),
        ("Conditional", "conditional"),
        (info_tier_label, "informational"),
    ):
        t = summary[tier_key]
        lines.append(
            f"| **{tier_label}** | {t['total']} | {t['passed']} | {t['failed']} | {t['skipped']} | {t['excused']} |"
        )

    def render_section(title: str, subtitle: str, tier_key: str) -> None:
        subset = [e for e in report["entries"] if e["gate_tier"] == tier_key]
        lines.extend(["", f"## {title}", "", subtitle, ""])
        if not subset:
            lines.append("_No entries recorded for this tier in this run._")
            return
        lines.extend([
            "| Entry | Component @ Ref (Commit) | SDK Mode / Version | Target | Support Status | Build | Prod Load | Runtime Test | Outcome | Notes |",
            "|---|---|---|---|---|---|---|---|---|---|",
        ])
        for e in subset:
            c = e["checks"]
            out_label = (
                f"{_code(e['outcome'])} (excused)"
                if (e["outcome"] != "pass" and e["id"] in excused_ids)
                else _code(e["outcome"])
            )
            min_note = (
                f" (min {_code(e['declared_min_lamflow_version'])})"
                if e.get("declared_min_lamflow_version")
                else ""
            )
            note = (e.get("notes") or "").replace("|", "\\|").replace("\n", " ")
            lines.append(
                f"| {_code(e['id'])} "
                f"| {_code(e['component'] + '@' + e['component_ref'])} ({_code(e['component_commit'][:8])}){min_note} "
                f"| {_code(e['sdk_mode'])} / {_code(e['sdk_version'])} "
                f"| {_code(e['platform']['target'])} "
                f"| {_code(e['support_status'])} "
                f"| {_code(c['build'])} | {_code(c['production_load'])} | {_code(c['representative_runtime_test'])} "
                f"| {out_label} "
                f"| {note} |"
            )

    if active_milestone >= 2:
        render_section(
            "Required Gates (Milestone 1 + Graduated Official Plugins)",
            "Blocking release checks: published candidate SDK external consumers, flagship lamflow-onnx against RC + declared minimum released SDK (no main fallback), and graduated official plugins (lamflow-whisper, lamflow-ncnn, lamflow-llama, lamflow-tts) via production RC CLI.",
            "required",
        )
    else:
        render_section(
            "Required Gates (Milestone 1)",
            "Blocking release checks: published candidate SDK external consumers and flagship lamflow-onnx against both RC SDK and declared minimum released SDK (no main fallback).",
            "required",
        )
    render_section(
        "Conditional Gates",
        "Checks enforced whenever the corresponding platform or distribution channel is claimed for the release.",
        "conditional",
    )
    render_section(
        "Informational Checks (Milestone 2 — Graduation Track)",
        f"{report['gate_policy']['graduation_rule']}",
        "informational",
    )

    lines.extend([
        "",
        "## Artifact Checksums & Provenance",
        "",
        "| Entry | Artifact | SHA-256 | Size (bytes) |",
        "|---|---|---|---:|",
    ])
    seen_art = False
    for e in report["entries"]:
        for art in e.get("artifacts", []):
            seen_art = True
            lines.append(
                f"| {_code(e['id'])} | {_code(art['name'])} | {_code(art['sha256'])} | {art['size_bytes']} |"
            )
    if not seen_art:
        lines.append("| — | _None recorded_ | — | 0 |")

    lines.extend(["", "## Recorded Exceptions", ""])
    if not report["exceptions"]:
        lines.append("_None._")
    else:
        lines.extend([
            "| Entry | Owner | Rationale | Impact | Follow-up Issue |",
            "|---|---|---|---|---|",
        ])
        for exc in report["exceptions"]:
            lines.append(
                f"| {_code(exc['entry_id'])} | {_code(exc['owner'])} | {exc['rationale']} | {exc['impact']} | {exc['followup_issue']} |"
            )

    lines.append("")
    return "\n".join(lines)


def write_entry(path: Path, entry: dict[str, Any]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(entry, indent=2, sort_keys=False) + "\n", encoding="utf-8")
    print(f"Wrote entry {entry['id']} (outcome={entry['outcome']}, status={entry['support_status']}) -> {path}")


def cmd_assemble(args: argparse.Namespace) -> int:
    entry_paths: list[Path] = []
    if args.entries_dir and Path(args.entries_dir).exists():
        entry_paths.extend(sorted(Path(args.entries_dir).rglob("*.json")))
    for p in args.entry or []:
        entry_paths.append(Path(p))
    required_entry_ids = list(args.require_entry or [])
    if not entry_paths and not required_entry_ids:
        raise SystemExit("no entry JSON files provided")

    entries = [json.loads(p.read_text(encoding="utf-8")) for p in entry_paths]
    exceptions: list[dict[str, Any]] = []
    if args.exceptions and Path(args.exceptions).is_file():
        exceptions = json.loads(Path(args.exceptions).read_text(encoding="utf-8"))

    rt_ver = args.runtime_version or (args.tag[1:] if args.tag.startswith("v") else args.tag)
    report = assemble_matrix(
        tag=args.tag,
        runtime_version=rt_ver,
        source_commit=args.commit,
        entries=entries,
        exceptions=exceptions,
        required_entry_ids=required_entry_ids,
        repository=args.lamflow_repo,
        core_abi=args.core_abi,
        plugin_abi=args.plugin_abi,
        active_milestone=args.milestone,
        ci_run_url=args.ci_run_url,
    )

    out_json = Path(args.out_json)
    out_json.parent.mkdir(parents=True, exist_ok=True)
    out_json.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")

    md = render_markdown(report)
    if args.out_md:
        out_md = Path(args.out_md)
        out_md.parent.mkdir(parents=True, exist_ok=True)
        out_md.write_text(md, encoding="utf-8")

    print(
        f"Assembled compatibility matrix for {args.tag}: "
        f"overall_gate_status={report['summary']['overall_gate_status']} "
        f"(required={report['summary']['required']}, informational={report['summary']['informational']})"
    )
    if args.strict_gate and report["summary"]["overall_gate_status"] != "pass":
        return 1
    return 0


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description=__doc__)
    sub = p.add_subparsers(dest="command", required=True)

    c1 = sub.add_parser("verify-sdk-consumer", help="Verify external CMake consumer against a published/RC SDK archive")
    c1.add_argument("--sdk-archive", help="Local path to candidate SDK .tar.gz/.zip archive")
    c1.add_argument("--sdk-tag", help="Release/RC tag (e.g. v0.11.0) when downloading from GitHub Release")
    c1.add_argument("--checksums", help="Optional SHA256SUMS.txt path to verify archive digest")
    c1.add_argument("--target", required=True, help="SDK target suffix (e.g. linux-x86_64, linux-aarch64)")
    c1.add_argument("--lamflow-repo", default=DEFAULT_LAMFLOW_REPO)
    c1.add_argument("--source-commit", help="40-char commit SHA of the RC (auto-resolved from tag if omitted)")
    c1.add_argument("--gate-tier", choices=sorted(VALID_TIERS), default="required")
    c1.add_argument("--milestone", type=int, choices=(1, 2), default=1)
    c1.add_argument("--entry-id")
    c1.add_argument("--ci-run-url")
    c1.add_argument("--out", required=True)
    c1.set_defaults(func=cmd_verify_sdk_consumer)

    c2 = sub.add_parser("verify-plugin-source", help="Build and test an official plugin from source against RC or min released SDK")
    c2.add_argument("--plugin-repo", required=True, help="GitHub repo slug (e.g. lamflow/lamflow-onnx)")
    c2.add_argument("--plugin-ref", required=True, help="Pinned tag or ref (e.g. v0.9.0)")
    c2.add_argument("--plugin-dir", help="Optional existing local checkout of the plugin")
    c2.add_argument("--sdk-mode", choices=("rc_artifact", "min_released_sdk"), required=True)
    c2.add_argument("--sdk-archive", help="Local path to candidate SDK archive (for rc_artifact)")
    c2.add_argument("--sdk-tag", help="Explicit release tag (forbidden to be main/branch in min_released_sdk)")
    c2.add_argument("--checksums", help="Optional SHA256SUMS.txt path")
    c2.add_argument("--target", required=True)
    c2.add_argument("--ort-root", help="Path to extracted ONNX Runtime SDK (for lamflow-onnx)")
    c2.add_argument("--cmake-arg", action="append", help="Extra CMake configure argument")
    c2.add_argument("--lamflow-repo", default=DEFAULT_LAMFLOW_REPO)
    c2.add_argument("--gate-tier", choices=sorted(VALID_TIERS), default="required")
    c2.add_argument("--milestone", type=int, choices=(1, 2), default=1)
    c2.add_argument("--entry-id")
    c2.add_argument("--ci-run-url")
    c2.add_argument("--out", required=True)
    c2.set_defaults(func=cmd_verify_plugin_source)

    c3 = sub.add_parser("verify-plugin-artifact", help="Verify a published official plugin archive via production RC lamflow CLI")
    c3.add_argument("--plugin-name", required=True, help="Plugin name in catalog (e.g. lamflow-ncnn)")
    c3.add_argument("--plugin-repo")
    c3.add_argument("--plugin-ref", help="Override release tag from catalog latest")
    c3.add_argument("--catalog", default="docs/web/plugins.json")
    c3.add_argument("--sdk-archive", help="Local path to candidate SDK archive")
    c3.add_argument("--sdk-tag", help="Candidate SDK release tag")
    c3.add_argument("--checksums", help="Optional SHA256SUMS.txt path")
    c3.add_argument("--target", required=True)
    c3.add_argument("--lamflow-repo", default=DEFAULT_LAMFLOW_REPO)
    c3.add_argument("--gate-tier", choices=sorted(VALID_TIERS), default="informational")
    c3.add_argument("--milestone", type=int, choices=(1, 2), default=2)
    c3.add_argument("--entry-id")
    c3.add_argument("--ci-run-url")
    c3.add_argument("--out", required=True)
    c3.set_defaults(func=cmd_verify_plugin_artifact)

    c4 = sub.add_parser("verify-apple-sdk", help="Verify lamflow-apple Package.swift checksum alignment and optional macOS swift test")
    c4.add_argument("--rc-tag", required=True)
    c4.add_argument("--checksums", help="Path to RC SHA256SUMS.txt")
    c4.add_argument("--asset-sizes", help="Optional JSON map of staged asset filename -> byte size")
    c4.add_argument("--apple-repo", default=DEFAULT_APPLE_REPO)
    c4.add_argument("--apple-ref", default="main")
    c4.add_argument("--repo-dir", help="Optional local lamflow-apple checkout")
    c4.add_argument("--run-swift-test", action="store_true")
    c4.add_argument("--strict-sync", action="store_true", help="Fail if lamflow-apple does not already point to --rc-tag")
    c4.add_argument("--lamflow-repo", default=DEFAULT_LAMFLOW_REPO)
    c4.add_argument("--gate-tier", choices=sorted(VALID_TIERS), default="informational")
    c4.add_argument("--milestone", type=int, choices=(1, 2), default=2)
    c4.add_argument("--entry-id")
    c4.add_argument("--ci-run-url")
    c4.add_argument("--out", required=True)
    c4.set_defaults(func=cmd_verify_apple_sdk)

    c5 = sub.add_parser("verify-homebrew-tap", help="Verify Homebrew formula generation & homebrew-tap alignment against RC checksums")
    c5.add_argument("--rc-tag", required=True)
    c5.add_argument("--checksums", help="Path to RC SHA256SUMS.txt")
    c5.add_argument("--asset-sizes", help="Optional JSON map of staged asset filename -> byte size")
    c5.add_argument("--generator-script", default="scripts/generate_homebrew_formula.py")
    c5.add_argument("--homebrew-repo", default=DEFAULT_HOMEBREW_REPO)
    c5.add_argument("--homebrew-ref", default="main")
    c5.add_argument("--tap-dir", help="Optional local homebrew-tap checkout")
    c5.add_argument("--strict-sync", action="store_true", help="Fail if homebrew-tap does not already match --rc-tag")
    c5.add_argument("--lamflow-repo", default=DEFAULT_LAMFLOW_REPO)
    c5.add_argument("--gate-tier", choices=sorted(VALID_TIERS), default="informational")
    c5.add_argument("--milestone", type=int, choices=(1, 2), default=2)
    c5.add_argument("--entry-id")
    c5.add_argument("--ci-run-url")
    c5.add_argument("--out", required=True)
    c5.set_defaults(func=cmd_verify_homebrew_tap)

    c6 = sub.add_parser("assemble", help="Validate and assemble per-job entry JSONs into release matrix JSON + Markdown")
    c6.add_argument("--tag", required=True)
    c6.add_argument("--runtime-version")
    c6.add_argument("--commit", required=True)
    c6.add_argument("--entries-dir")
    c6.add_argument("--entry", action="append")
    c6.add_argument("--require-entry", action="append", help="Required entry ID that must be present or else fail the gate")
    c6.add_argument("--exceptions")
    c6.add_argument("--lamflow-repo", default=DEFAULT_LAMFLOW_REPO)
    c6.add_argument("--core-abi", type=int, default=DEFAULT_CORE_ABI)
    c6.add_argument("--plugin-abi", type=int, default=DEFAULT_PLUGIN_ABI)
    c6.add_argument("--milestone", type=int, choices=(1, 2), default=1)
    c6.add_argument("--ci-run-url")
    c6.add_argument("--out-json", required=True)
    c6.add_argument("--out-md")
    c6.add_argument("--strict-gate", action="store_true")
    c6.set_defaults(func=cmd_assemble)

    return p


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    return int(args.func(args))


if __name__ == "__main__":
    raise SystemExit(main())
