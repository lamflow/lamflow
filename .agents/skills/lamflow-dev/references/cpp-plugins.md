# C++ kernels and out-of-tree plugins

## Authoring a C++ plugin (`lamflow/plugin.hpp`)

Include `<lamflow/plugin.hpp>` (instead of `<lamflow/flow.hpp>`) in every
translation unit of an out-of-tree plugin so static kernel and type
registrations are queued and flushed synchronously when the host invokes
`lamflow_kernel_plugin_register`. Place `LAMFLOW_DEFINE_KERNEL_PLUGIN()` in
**exactly one** translation unit of the shared library.

```cpp
#include <cstdint>
#include <lamflow/plugin.hpp>

// Cross-toolchain stable custom packet type (declare in a shared header).
struct DetectionBox {
  float x, y, w, h, score;
  int32_t class_id;
};
LAMFLOW_DECLARE_TYPE_NAME(DetectionBox, "myproj.DetectionBox")

namespace {

class BoxFilterKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    const size_t box_in = c.InputId("BOX", 0);
    if (box_in != LAMFLOW_INVALID_ID) {
      c.InputSet<DetectionBox>(box_in);
    } else {
      c.InputSet<DetectionBox>(0);
    }
    c.OutputSet<DetectionBox>(0);
    c.RequireSidePacket("min_score");
  }

  lamflow::Status Initialize(lamflow::Context& cc) override {
    default_min_ = cc.OptionF64("default_min", 0.5);
    box_in_ = cc.InputId("BOX", 0);
    if (box_in_ == LAMFLOW_INVALID_ID) box_in_ = 0;
    return lamflow::Status::Ok();
  }

  lamflow::Status Process(lamflow::Context& cc) override {
    double threshold = default_min_;
    if (cc.HasSidePacket("min_score")) {
      cc.SidePacket("min_score").AsF64(&threshold);
    }
    const auto* box = cc.Input(box_in_).Get<DetectionBox>();
    LAMFLOW_RET_CHECK_MSG(cc, box != nullptr, "input must carry DetectionBox");
    if (box->score >= threshold) {
      cc.Forward(box_in_, 0);
    } else {
      cc.SetNextTimestampBound(0, cc.InputTimestamp() + 1);
    }
    return lamflow::Status::Ok();
  }

 private:
  size_t box_in_ = 0;
  double default_min_ = 0.5;
};

}  // namespace

LAMFLOW_REGISTER_KERNEL_AS(BoxFilterKernel, "BoxFilter")
// Declare minimum runtime version + required host features in the DSO itself.
// Guard with #ifdef when building against pre-0.11 SDK headers (e.g., v0.5.1).
#ifdef LAMFLOW_DEFINE_KERNEL_PLUGIN_COMPAT_EX
LAMFLOW_DEFINE_KERNEL_PLUGIN_COMPAT_EX("0.7.0", 0, "")
#else
LAMFLOW_DEFINE_KERNEL_PLUGIN()
#endif
```

### Contract patterns supported by `lamflow kernels --contracts`

- **Fixed positional:** `c.InputSetBuiltin(0, LAMFLOW_TYPE_BUFFER)`,
  `c.OutputSet<MyStruct>(0)`, `c.InputSetAny(1)`.
- **Tagged ports:** resolve via `size_t id = c.InputId("VIDEO", 0);` (check
  `id != LAMFLOW_INVALID_ID`) and pass `id` to `InputSet*` / `OutputSet*`.
- **Optional / variadic ports:** checking `if (c.NumInputs() != 0)` or looping
  `for (size_t i = 0; i < c.NumOutputs(); ++i)` is probed automatically and
  reported as `"status": "dynamic"` with `optional` / `variadic` flags.
- **Custom types:** wrap structs shared across compilers or separate plugins
  with `LAMFLOW_DECLARE_TYPE_NAME(T, "namespace.TypeName")` before any
  `Packet` or `Contract` call; otherwise C++ RTTI `typeid(T).name()` differs
  across toolchains.

## C++ `KernelRunner` unit test

Include `<lamflow/flow.hpp>` in test executables linked against `lamflow::lamflow`:

```cpp
#include <cassert>
#include <lamflow/flow.hpp>

void test_box_filter() {
  lamflow::KernelRunner runner("BoxFilter", /*input_ports=*/1, /*output_ports=*/1);
  assert(runner.set_options_json(R"({"default_min": 0.4})").ok());
  assert(runner.set_side_packet("min_score", lamflow::Packet::FromF64(0.5)).ok());
  assert(runner.initialize().ok());
  assert(runner.begin_run().ok());

  DetectionBox keep{0, 0, 10, 10, 0.9f, 1};
  assert(runner.add_input(0, lamflow::Packet::Make<DetectionBox>(keep)).ok());
  assert(runner.process(100).ok());

  auto out = runner.try_next(0);
  assert(out.has_value() && out->Get<DetectionBox>()->class_id == 1);

  assert(runner.end_run(LAMFLOW_TERMINATION_NORMAL).ok());
  assert(runner.shutdown().ok());
}
```

## Out-of-tree CMake & platform link rules

Against an installed LamFlow SDK, use `find_package(lamflow REQUIRED)` with
`lamflow_add_plugin()` (or link `lamflow::plugin` directly) so `LAMFLOW_KERNEL_PLUGIN=1`,
C++17, PIC, macOS `.dylib` suffix / `-Wl,-undefined,dynamic_lookup`, and Windows
import-library wiring (`lib/lamflow_cli.lib` for CLI SDKs or `lamflow::core` for
shared-core SDKs) are configured automatically without linking a second engine:

```cmake
cmake_minimum_required(VERSION 3.18)
project(lamflow_my_plugin LANGUAGES CXX)

find_package(lamflow REQUIRED)

lamflow_add_plugin(lamflow_my_plugin my_plugin.cc)
```

When the SDK was built with `-DLAMFLOW_BUILD_CLI=ON`, `lamflow::cli`
(`LAMFLOW_CLI_EXECUTABLE`) is also exported for `CTest` smoke checks. On Linux
and macOS, the same `lamflow_add_plugin()` binary loads in both `lamflow` CLI
(`LAMFLOW_KERNEL_PATH`) and Python (`lamflow.load_plugin(path)`).

| Platform | Suffix | Link & dependency rules |
|---|---|---|
| Linux | `.so`, `.so.*` | Unresolved `lamflow_*` symbols; match host C++ stdlib ABI. Keep internal template state hidden when overriding symbol visibility so independent plugins cannot interpose each other's registration queues. |
| macOS | `.dylib` | Pass `-Wl,-undefined,dynamic_lookup`; leave host `lamflow_*` symbols dynamic. |
| Windows | `.dll` | Link against `lamflow_cli.lib` and match MSVC runtime. Place private dependency DLLs beside the plugin; give distinct private DLLs distinct basenames across plugin directories. |

## Cross-plugin zero-copy GPU buffers (`LamFlowGpuBuffer`)

Include `<lamflow/gpu_buffer.hpp>` (zero GPU SDK dependencies) to exchange device
buffers across independent plugins under the canonical custom type name
`"lamflow.gpu.Buffer"` (ABI v1, additive on Core ABI v6 / Plugin ABI v3). Register
with `LAMFLOW_REGISTER_GPU_BUFFER_TYPE()`, inspect with `lamflow::gpu::TryGet(pkt)`,
and fall back cleanly via `lamflow::gpu::HostMapGuard` when crossing GPU backends.
See `docs/gpu-buffer-contract.md` for `VK_BUFFER` / `AHARDWAREBUFFER` / `DMABUF` /
`OPENCL_MEM` handles, `export_memory_fd` cross-`VkDevice` sharing, and sync rules.

## Core ABI v6 & Plugin ABI v3 verification checklist

Every plugin shared library must satisfy all of the following before release:

1. **Exact C exports** (default visibility; `LAMFLOW_DEFINE_KERNEL_PLUGIN()`
   generates all three):
   - `uint32_t lamflow_kernel_plugin_abi_version(void)` returning `3`
     (`LAMFLOW_KERNEL_PLUGIN_ABI_VERSION`).
   - `uint32_t lamflow_kernel_plugin_core_abi_version(void)` returning `6`
     (`LAMFLOW_ABI_VERSION`).
   - `LamFlowStatus lamflow_kernel_plugin_register(const LamFlowKernelPluginApi* api)`.
2. **Thread-affine synchronous registration:** submit every kernel and custom
   type via `api->register_kernel` / `api->register_type` on the entry point's
   calling thread before returning; the host validates and publishes the entire
   discovered plugin batch atomically.
3. **Raw C vtable safety:** when authoring a pure-C plugin (`lamflow/plugin.h`),
   set `vt.create = NULL` for stateless kernels (returning `NULL` from a
   non-NULL `create` fails construction in Core ABI v6) and check
   `api->struct_size >= sizeof(LamFlowKernelPluginApi)`,
   `api->abi_version == LAMFLOW_KERNEL_PLUGIN_ABI_VERSION`, and
   `api->core_abi_version() == LAMFLOW_ABI_VERSION`.
4. **Export & contract smoke checks:**

   ```bash
   # Linux: confirm required plugin exports and no bundled liblamflow linkage
   nm -D --defined-only liblamflow_my_plugin.so | grep lamflow_kernel_plugin_
   ldd liblamflow_my_plugin.so | grep -i lamflow || echo "OK: no direct liblamflow link"

   # Validate manifest + probe DSO compatibility & host environment
   lamflow plugin verify --manifest plugin.yaml --json
   LAMFLOW_KERNEL_PATH=/path/to/plugin_dir lamflow plugin doctor --json

   # Discover and statically probe all contracts through the host CLI
   LAMFLOW_KERNEL_PATH=/path/to/plugin_dir lamflow kernels --json --contracts
   LAMFLOW_KERNEL_PATH=/path/to/plugin_dir lamflow check-config smoke.yaml --json
   LAMFLOW_KERNEL_PATH=/path/to/plugin_dir lamflow run smoke.yaml --json
   ```

5. **Repo CTest plugin suite** (when developing inside the LamFlow checkout):

   ```bash
   cmake -S . -B build -G Ninja -DLAMFLOW_BUILD_CLI=ON -DLAMFLOW_BUILD_TESTS=ON
   cmake --build build
   ctest --test-dir build -R 'kernel_plugin_cli|plugin_batch_rollback_recovery|python_plugin_loader' --output-on-failure
   ```
