"""Prototype a tensor kernel in Python via zero-copy DLPack, then swap in a native plugin.

Run with:
    python lamflow/examples/python/dlpack_zero_copy.py

No PyTorch installation is required (uses NumPy's built-in DLPack support, and
automatically works with torch.from_dlpack / jax.dlpack.from_dlpack too).
"""

from __future__ import annotations

import numpy as np
import lamflow


@lamflow.kernel("PyScaleShift")
class PyScaleShift(lamflow.Kernel):
    """Prototype tensor kernel using zero-copy DLPack views."""

    @staticmethod
    def get_contract(c: lamflow.Contract) -> None:
        c.input_set_any(0)
        c.output_set_any(0)

    def begin_run(self, cc: lamflow.Context) -> None:
        self.scale = cc.option_float("scale", 2.0)
        self.bias = cc.option_float("bias", 1.0)

    def process(self, cc: lamflow.Context) -> None:
        pkt = cc.input(0)
        # Zero-copy view of either LamFlowBuffer or host-accessible LamFlowGpuBuffer.
        x = np.from_dlpack(pkt)
        y = (x * self.scale + self.bias).astype(np.float32, copy=False)
        cc.emit(0, lamflow.from_dlpack(y))


GRAPH_YAML = """
input_ports: [frame]
output_ports: [out]
nodes:
  - name: transform
    kernel: PyScaleShift
    input_ports: [frame]
    output_ports: [out]
    options:
      scale: 2.0
      bias: 1.0
"""


def main() -> None:
    src = np.arange(12, dtype=np.float32).reshape(3, 4)
    src_addr = src.__array_interface__["data"][0]

    # 1. Host LamFlowBuffer zero-copy round-trip.
    pkt = lamflow.from_dlpack(src, ts=0)
    view = np.from_dlpack(pkt)
    assert view.__array_interface__["data"][0] == src_addr, "expected zero-copy view"

    # 2. LamFlowGpuBuffer host-pinned zero-copy round-trip through Graph.
    gpu_pkt = lamflow.Packet.from_dlpack_gpu(src, ts=1)
    print("LamFlowGpuBuffer metadata:", gpu_pkt.gpu_buffer_info())

    with lamflow.Graph.from_yaml(GRAPH_YAML) as g:
        poller = g.add_poller("out")
        g.start()
        g.input("frame").send(pkt)
        g.input("frame").send(gpu_pkt)
        g.close_all_inputs()

        out0 = np.from_dlpack(poller.next())
        out1 = np.from_dlpack(poller.next())
        g.wait_done()

    np.testing.assert_allclose(out0, src * 2.0 + 1.0)
    np.testing.assert_allclose(out1, src * 2.0 + 1.0)
    print("Zero-copy DLPack pipeline succeeded! Output shape:", out0.shape)


if __name__ == "__main__":
    main()
