/*
 * gpu_buffer_test.cc — Core C + C++ contract tests for LamFlowGpuBuffer
 * ("lamflow.gpu.Buffer"). Runs everywhere without GPU hardware.
 */
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "lamflow/flow.hpp"
#include "lamflow/gpu_buffer.hpp"

namespace {

void Check(bool cond, const char* msg) {
  if (!cond) {
    throw std::runtime_error(std::string("CHECK failed: ") + msg);
  }
}

void TestTypeIdAndRegistration() {
  const uint64_t c_id = lamflow_gpu_buffer_type_id();
  const uint64_t cpp_id = lamflow::gpu::TypeId();
  const uint64_t expected =
      lamflow::NormalizeTypeId(lamflow::Fnv1a("lamflow.gpu.Buffer"));
  Check(c_id == expected, "C type id matches FNV-1a");
  Check(cpp_id == expected, "C++ type id matches FNV-1a");
  Check(c_id >= 16, "custom type id avoids builtin range");

  // Registration must be idempotent across repeated C and C++ calls
  // (simulating multiple plugins registering LamFlowGpuBuffer in the same process).
  Check(lamflow_gpu_buffer_register_type() == LAMFLOW_OK,
        "first C register_type");
  Check(lamflow_gpu_buffer_register_type() == LAMFLOW_OK,
        "second C register_type is idempotent");
  lamflow::gpu::RegisterType();
}

void TestDescriptorValidation() {
  LamFlowGpuBuffer buf;
  lamflow_gpu_buffer_init(&buf);
  Check(buf.version == LAMFLOW_GPU_BUFFER_ABI_VERSION, "init version");
  Check(buf.struct_size == sizeof(LamFlowGpuBuffer), "init struct_size");
  Check(lamflow_gpu_buffer_validate(&buf) == LAMFLOW_ERR_INVALID_ARG,
        "NONE handle kind is rejected");

  buf.handle_kind = LAMFLOW_GPU_HANDLE_HOST_BUFFER;
  buf.width = 4;
  buf.height = 4;
  buf.channels = 3;
  buf.format = LAMFLOW_GPU_FORMAT_RGB8;
  buf.dtype = LAMFLOW_DTYPE_U8;
  buf.byte_size = 4 * 4 * 3;
  Check(lamflow_gpu_buffer_validate(&buf) == LAMFLOW_OK,
        "valid HOST_BUFFER descriptor passes");

  buf.version = 999;
  Check(lamflow_gpu_buffer_validate(&buf) == LAMFLOW_ERR_UNSUPPORTED,
        "bad version rejected");
  buf.version = LAMFLOW_GPU_BUFFER_ABI_VERSION;

  buf.struct_size = 8;
  Check(lamflow_gpu_buffer_validate(&buf) == LAMFLOW_ERR_INVALID_ARG,
        "too-small struct_size rejected");
  buf.struct_size = sizeof(LamFlowGpuBuffer);

  buf.ndim = LAMFLOW_GPU_MAX_NDIM + 1;
  Check(lamflow_gpu_buffer_validate(&buf) == LAMFLOW_ERR_INVALID_ARG,
        "ndim > LAMFLOW_GPU_MAX_NDIM rejected");
  buf.ndim = 0;

  buf.plane_count = LAMFLOW_GPU_MAX_PLANES + 1;
  Check(lamflow_gpu_buffer_validate(&buf) == LAMFLOW_ERR_INVALID_ARG,
        "plane_count > LAMFLOW_GPU_MAX_PLANES rejected");
  buf.plane_count = 0;

  buf.handle_kind = LAMFLOW_GPU_HANDLE_DMABUF;
  buf.handle.dmabuf.fd = -1;
  Check(lamflow_gpu_buffer_validate(&buf) == LAMFLOW_ERR_INVALID_ARG,
        "DMABUF with fd < 0 rejected");
  buf.handle.dmabuf.fd = 42;
  Check(lamflow_gpu_buffer_validate(&buf) == LAMFLOW_OK,
        "DMABUF with valid fd passes");

  buf.handle_kind = LAMFLOW_GPU_HANDLE_AHARDWAREBUFFER;
  buf.handle.ahb.ptr = nullptr;
  Check(lamflow_gpu_buffer_validate(&buf) == LAMFLOW_ERR_INVALID_ARG,
        "AHardwareBuffer null rejected");
  int fake_ahb = 1;
  buf.handle.ahb.ptr = &fake_ahb;
  Check(lamflow_gpu_buffer_validate(&buf) == LAMFLOW_OK,
        "AHardwareBuffer non-null passes");

  buf.handle_kind = LAMFLOW_GPU_HANDLE_IOSURFACE;
  buf.handle.iosurface.ptr = nullptr;
  Check(lamflow_gpu_buffer_validate(&buf) == LAMFLOW_ERR_INVALID_ARG,
        "IOSurface null rejected");
  buf.handle.iosurface.ptr = &fake_ahb;
  Check(lamflow_gpu_buffer_validate(&buf) == LAMFLOW_OK,
        "IOSurface non-null passes");
}

struct SyncAndMapState {
  std::vector<float> data;
  std::atomic<int> wait_calls{0};
  std::atomic<int> map_calls{0};
  std::atomic<int> unmap_calls{0};
  std::atomic<bool> waited_before_map{false};
  std::atomic<bool> fail_timeout{false};
  std::atomic<int>* destroy_counter = nullptr;

  ~SyncAndMapState() {
    if (destroy_counter != nullptr) {
      destroy_counter->fetch_add(1, std::memory_order_relaxed);
    }
  }
};

int FakeWait(void* ctx, uint64_t /*timeout_ns*/) {
  auto* st = static_cast<SyncAndMapState*>(ctx);
  st->wait_calls.fetch_add(1, std::memory_order_relaxed);
  if (st->fail_timeout.load(std::memory_order_relaxed)) {
    return LAMFLOW_ERR_TIMEOUT;
  }
  return LAMFLOW_OK;
}

int FakeMap(void* owner_ctx, void** out_ptr, size_t* out_size) {
  auto* st = static_cast<SyncAndMapState*>(owner_ctx);
  if (st->wait_calls.load(std::memory_order_relaxed) > 0) {
    st->waited_before_map.store(true, std::memory_order_relaxed);
  }
  st->map_calls.fetch_add(1, std::memory_order_relaxed);
  *out_ptr = st->data.data();
  *out_size = st->data.size() * sizeof(float);
  return LAMFLOW_OK;
}

void FakeUnmap(void* owner_ctx, void* /*ptr*/) {
  auto* st = static_cast<SyncAndMapState*>(owner_ctx);
  st->unmap_calls.fetch_add(1, std::memory_order_relaxed);
}

void TestSyncMapAndDownload() {
  std::atomic<int> destroyed{0};
  auto state = std::make_shared<SyncAndMapState>();
  state->data = {1.5f, -2.25f, 3.75f, 4.0f, 5.5f, -6.0f};
  state->destroy_counter = &destroyed;

  LamFlowGpuBuffer desc = lamflow::gpu::MakeDescriptor();
  desc.handle_kind = LAMFLOW_GPU_HANDLE_HOST_BUFFER;
  desc.memory_space = LAMFLOW_GPU_MEMORY_HOST_PINNED;
  desc.width = 3;
  desc.height = 2;
  desc.channels = 1;
  const int64_t tshape[3] = {1, 2, 3};
  lamflow::gpu::SetTensorShape(desc, 3, tshape, LAMFLOW_DTYPE_F32, LAMFLOW_GPU_LAYOUT_NCHW);
  desc.handle.host_buffer.ptr = state->data.data();
  desc.handle.host_buffer.size = state->data.size() * sizeof(float);
  desc.sync.kind = LAMFLOW_GPU_SYNC_CALLBACK;
  desc.sync.wait_fn = &FakeWait;
  desc.sync.sync_ctx = state.get();
  desc.owner_ctx = state.get();
  desc.host_map = &FakeMap;
  desc.host_unmap = &FakeUnmap;

  {
    lamflow::Packet pkt = lamflow::gpu::MakePacket(desc, state);
    state.reset();  // Packet now solely owns SyncAndMapState.
    Check(destroyed.load() == 0, "owner alive while packet lives");

    const LamFlowGpuBuffer* got = lamflow::gpu::TryGet(pkt);
    Check(got != nullptr, "TryGet returns descriptor");
    Check(got->ndim == 3 && got->tensor_shape[0] == 1 &&
              got->tensor_shape[1] == 2 && got->tensor_shape[2] == 3,
          "tensor shape preserved");

    // Verify timeout propagation before mapping.
    auto* st_raw = static_cast<SyncAndMapState*>(got->owner_ctx);
    st_raw->fail_timeout.store(true);
    bool threw_timeout = false;
    try {
      lamflow::gpu::HostMapGuard guard(*got);
      (void)guard;
    } catch (const std::exception&) {
      threw_timeout = true;
    }
    Check(threw_timeout, "HostMapGuard throws on sync timeout");
    Check(st_raw->map_calls.load() == 0,
          "host_map not invoked when sync fails");

    // Now succeed and verify wait -> map -> read -> unmap sequence.
    st_raw->fail_timeout.store(false);
    {
      lamflow::gpu::HostMapGuard guard(*got);
      Check(st_raw->waited_before_map.load(), "sync waited before host_map");
      Check(guard.byte_size() == 6 * sizeof(float), "mapped byte size matches");
      const auto* floats = static_cast<const float*>(guard.data());
      Check(std::fabs(floats[0] - 1.5f) < 1e-6f &&
                std::fabs(floats[5] - (-6.0f)) < 1e-6f,
            "mapped payload matches");
    }
    Check(st_raw->map_calls.load() == 1 && st_raw->unmap_calls.load() == 1,
          "host_unmap called on guard exit");

    // DownloadToCpuPacket produces a standard LamFlowBuffer with matching shape & bytes.
    lamflow::Packet cpu = lamflow::gpu::DownloadToCpuPacket(*got);
    LamFlowBuffer cpu_buf{};
    Check(cpu.AsBuffer(&cpu_buf), "downloaded packet is LamFlowBuffer");
    Check(cpu_buf.dtype == LAMFLOW_DTYPE_F32 && cpu_buf.ndim == 3 &&
              cpu_buf.shape[0] == 1 && cpu_buf.shape[1] == 2 &&
              cpu_buf.shape[2] == 3,
          "downloaded LamFlowBuffer metadata matches");
    const auto* out_f = static_cast<const float*>(cpu_buf.data);
    Check(std::fabs(out_f[2] - 3.75f) < 1e-6f,
          "downloaded LamFlowBuffer values match");
  }
  Check(destroyed.load() == 1,
        "owner destructor runs once when final packet drops");
}

void TestGraphHostRoundTripAndFanOut() {
  // Emit a 2x3x3 U8 buffer -> GpuBufferFromHost -> fan out to TWO GpuBufferToHost sinks!
  const char* yaml = R"(
    input_ports: [in_img]
    output_ports: [out_a, out_b]
    nodes:
      - name: wrap
        kernel: GpuBufferFromHost
        input_ports: [in_img]
        output_ports: [gpu]
      - name: sink_a
        kernel: GpuBufferToHost
        input_ports: [gpu]
        output_ports: [out_a]
      - name: sink_b
        kernel: GpuBufferToHost
        input_ports: [gpu]
        output_ports: [out_b]
  )";

  lamflow::Graph g = lamflow::Graph::from_yaml(yaml);
  lamflow::Poller poller_a = g.add_poller("out_a");
  lamflow::Poller poller_b = g.add_poller("out_b");
  Check(g.start().ok(), (std::string("graph start failed: ") + g.last_error()).c_str());

  const int64_t shape[3] = {2, 3, 3};
  LamFlowBuffer in_buf{};
  lamflow::Packet in_pkt =
      lamflow::Packet::NewBuffer(3, shape, LAMFLOW_DTYPE_U8, &in_buf);
  auto* bytes = static_cast<uint8_t*>(in_buf.data);
  for (int i = 0; i < 18; ++i) bytes[i] = static_cast<uint8_t>(i * 11 + 3);
  in_pkt.At(100);
  auto in_port = g.input("in_img");
  Check(in_port.send(std::move(in_pkt)).ok(), "send failed");
  in_port.close();

  auto a = poller_a.next_timeout(5000);
  auto b = poller_b.next_timeout(5000);
  Check(g.finish().ok(), (std::string("graph finish failed: ") + g.last_error()).c_str());
  Check(a.has_value() && b.has_value(), "both fan-out branches emitted");
  Check(a->Timestamp() == 100 && b->Timestamp() == 100,
        "timestamps preserved through GpuBuffer");

  LamFlowBuffer ba{}, bb{};
  Check(a->AsBuffer(&ba) && b->AsBuffer(&bb), "fan-out packets are buffers");
  Check(ba.ndim == 3 && ba.shape[0] == 2 && ba.shape[1] == 3 &&
            ba.shape[2] == 3 && ba.dtype == LAMFLOW_DTYPE_U8,
        "fan-out shape/dtype matches");
  Check(std::memcmp(ba.data, bb.data, 18) == 0,
        "fan-out payloads identical");
  for (int i = 0; i < 18; ++i) {
    Check(static_cast<const uint8_t*>(ba.data)[i] ==
              static_cast<uint8_t>(i * 11 + 3),
          "payload byte matches input");
  }
}

}  // namespace

int main() {
  try {
    TestTypeIdAndRegistration();
    TestDescriptorValidation();
    TestSyncMapAndDownload();
    TestGraphHostRoundTripAndFanOut();
    std::printf("gpu_buffer_test: ALL PASSED\n");
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "gpu_buffer_test FAILED: %s\n", e.what());
    return 1;
  }
}
