"""Tests for lamflow.load_plugin() — out-of-tree Plugin ABI v3 / Core ABI v6 loading."""

from __future__ import annotations

import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest

import lamflow

_REPO_INCLUDE = pathlib.Path(__file__).resolve().parents[2] / "include"

_VALID_PLUGIN_SRC = r"""
#include "lamflow/plugin.hpp"
#include <cstdint>

namespace {
class PyLoadedScaleKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSetBuiltin(0, LAMFLOW_TYPE_I64);
    c.OutputSetBuiltin(0, LAMFLOW_TYPE_I64);
  }
  lamflow::Status Initialize(lamflow::Context& cc) override {
    factor_ = cc.OptionI64("factor", 2);
    return lamflow::Status::Ok();
  }
  lamflow::Status Process(lamflow::Context& cc) override {
    int64_t value = 0;
    LAMFLOW_RET_CHECK_MSG(cc, cc.Input(0).AsI64(&value), "expected I64");
    cc.Emit(0, lamflow::Packet::FromI64(value * factor_));
    return lamflow::Status::Ok();
  }
 private:
  int64_t factor_ = 2;
};
}  // namespace

LAMFLOW_REGISTER_KERNEL_AS(PyLoadedScaleKernel, "PyLoadedScale")
LAMFLOW_DEFINE_KERNEL_PLUGIN()
"""

_DUPLICATE_PLUGIN_SRC = r"""
#include "lamflow/plugin.hpp"

namespace {
class NeverPublishedKernel : public lamflow::Kernel {
 public:
  lamflow::Status Process(lamflow::Context&) override { return lamflow::Status::Ok(); }
};
class DuplicateScaleKernel : public lamflow::Kernel {
 public:
  lamflow::Status Process(lamflow::Context&) override { return lamflow::Status::Ok(); }
};
}  // namespace

LAMFLOW_REGISTER_KERNEL_AS(NeverPublishedKernel, "PyLoadedNeverPublished")
LAMFLOW_REGISTER_KERNEL_AS(DuplicateScaleKernel, "PyLoadedScale")
LAMFLOW_DEFINE_KERNEL_PLUGIN()
"""

_CORE_ABI_MISMATCH_SRC = r"""
#include "lamflow/plugin.h"
extern "C" {
LAMFLOW_PLUGIN_EXPORT uint32_t lamflow_kernel_plugin_abi_version(void) {
  return LAMFLOW_KERNEL_PLUGIN_ABI_VERSION;
}
LAMFLOW_PLUGIN_EXPORT uint32_t lamflow_kernel_plugin_core_abi_version(void) {
  return 5u;
}
LAMFLOW_PLUGIN_EXPORT LamFlowStatus lamflow_kernel_plugin_register(const LamFlowKernelPluginApi*) {
  return LAMFLOW_OK;
}
}
"""


def _find_cxx() -> str | None:
    for env_var in ("CXX",):
        cand = os.environ.get(env_var)
        if cand and shutil.which(cand):
            return cand
    for name in ("c++", "g++", "clang++"):
        found = shutil.which(name)
        if found:
            return found
    return None


def _compile_posix_plugin(cxx: str, src_text: str, out_path: pathlib.Path) -> pathlib.Path:
    src_path = out_path.with_suffix(".cc")
    src_path.write_text(src_text, encoding="utf-8")
    cmd = [
        cxx,
        "-std=c++17",
        "-shared",
        "-fPIC",
        "-DLAMFLOW_KERNEL_PLUGIN=1",
        f"-I{_REPO_INCLUDE}",
        str(src_path),
        "-o",
        str(out_path),
    ]
    if sys.platform == "darwin":
        cmd.append("-Wl,-undefined,dynamic_lookup")
    subprocess.run(cmd, check=True, capture_output=True, text=True)
    return out_path


@lamflow.kernel("PyLoadPluginAddBias")
class _PyAddBias(lamflow.Kernel):
    def initialize(self, cc: lamflow.Context) -> None:
        self.bias = cc.option_int("bias", 0)

    def process(self, cc: lamflow.Context) -> None:
        val = cc.input(0).as_int()
        assert val is not None
        cc.emit(0, val + self.bias)


class LoadPluginTest(unittest.TestCase):
    def test_rejects_invalid_paths(self) -> None:
        with self.assertRaisesRegex(RuntimeError, "must not be empty"):
            lamflow.load_plugin("")
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = pathlib.Path(tmp)
            with self.assertRaisesRegex(RuntimeError, "does not exist"):
                lamflow.load_plugin(tmp_path / "does_not_exist.so")
            with self.assertRaisesRegex(RuntimeError, "not a regular file"):
                lamflow.load_plugin(tmp_path)

    @unittest.skipIf(sys.platform == "win32", "POSIX unresolved-core plugin compile test")
    def test_load_unresolved_posix_plugin_and_rollback(self) -> None:
        cxx = _find_cxx()
        if cxx is None or not (_REPO_INCLUDE / "lamflow" / "plugin.hpp").is_file():
            self.skipTest("C++ compiler or LamFlow SDK headers unavailable")

        suffix = ".dylib" if sys.platform == "darwin" else ".so"
        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = pathlib.Path(tmp)
            valid_so = _compile_posix_plugin(
                cxx, _VALID_PLUGIN_SRC, tmp_dir / f"libpy_loaded_scale{suffix}"
            )
            dup_so = _compile_posix_plugin(
                cxx, _DUPLICATE_PLUGIN_SRC, tmp_dir / f"libpy_loaded_dup{suffix}"
            )
            abi_so = _compile_posix_plugin(
                cxx, _CORE_ABI_MISMATCH_SRC, tmp_dir / f"libpy_loaded_v5{suffix}"
            )

            # Load using PathLike, verify idempotent reload via same path and symlink.
            lamflow.load_plugin(valid_so)
            lamflow.load_plugin(str(valid_so))
            alias = tmp_dir / f"libpy_loaded_alias{suffix}"
            alias.symlink_to(valid_so)
            lamflow.load_plugin(alias)

            # Execute the out-of-tree C++ plugin chained with a Python @lamflow.kernel.
            yaml = """
executors:
  - { name: host, type: DelegatingExecutor }
nodes:
  - { name: scale, kernel: PyLoadedScale, input_ports: [in], output_ports: [scaled], options: { factor: 4 } }
  - { name: bias,  kernel: PyLoadPluginAddBias, executor: host, input_ports: [scaled], output_ports: [out], options: { bias: 3 } }
input_ports: [in]
output_ports: [out]
"""
            with lamflow.Graph.from_yaml(yaml) as g:
                out = g.add_poller("out")
                g.start()
                g.input("in").send(10, ts=0)
                g.input("in").close()
                pkt = out.next(timeout=5.0)
                self.assertIsNotNone(pkt)
                self.assertEqual(pkt.as_int(), 43)
                g.wait_done(timeout=5.0)

            # Core ABI v5 mismatch must fail cleanly before registration.
            with self.assertRaisesRegex(RuntimeError, "requires core ABI version 5"):
                lamflow.load_plugin(abi_so)

            # Duplicate kernel must fail atomically without publishing earlier staged kernels.
            with self.assertRaises(RuntimeError):
                lamflow.load_plugin(dup_so)
            with self.assertRaises(RuntimeError):
                lamflow.KernelRunner("PyLoadedNeverPublished", 1, 1)

            # Previously registered plugin remains usable.
            with lamflow.KernelRunner("PyLoadedScale", 1, 1, options={"factor": 5}) as runner:
                runner.initialize()
                runner.begin_run()
                runner.add_input(0, 6)
                runner.process(0)
                res = runner.try_next(0)
                self.assertIsNotNone(res)
                self.assertEqual(res.as_int(), 30)
                runner.end_run(lamflow.TerminationKind.NORMAL)
                runner.shutdown()


if __name__ == "__main__":
    unittest.main()
