# C / C++ guide

The engine exposes exactly one stable interface: the **C ABI** declared in
[`lamflow/flow.h`](https://github.com/lamflow/lamflow/blob/main/lamflow/include/lamflow/flow.h). Everything
else is optional convenience layered on top of it:

| Header | Purpose | Part of the ABI? |
|---|---|---|
| [`flow.h`](https://github.com/lamflow/lamflow/blob/main/lamflow/include/lamflow/flow.h) | Core ABI v6 — graphs, packets, kernels, contexts, live options, and unified plugin loading. Pure C, includable from C and C++. | **Yes — frozen for 0.5.x–0.11.x** |
| [`plugin.h`](https://github.com/lamflow/lamflow/blob/main/lamflow/include/lamflow/plugin.h) | Plugin ABI v3 — versioned entrypoint for runtime-loadable shared-library plugins. | **Yes — frozen for 0.5.x–0.11.x** |
| [`flow.hpp`](https://github.com/lamflow/lamflow/blob/main/lamflow/include/lamflow/flow.hpp) | Header-only C++ sugar for writing hosts and kernels: `lamflow::Graph`, `Kernel`, `Packet`, `Context`, `Contract`, `KernelRunner`. Zero runtime overhead — built on `flow.h`. | No |
| [`plugin.hpp`](https://github.com/lamflow/lamflow/blob/main/lamflow/include/lamflow/plugin.hpp) | Header-only C++ helper macros (`LAMFLOW_DEFINE_PLUGIN`) for Plugin ABI v3 shared libraries. | No |
| [`mat.hpp`](https://github.com/lamflow/lamflow/blob/main/lamflow/include/lamflow/mat.hpp) | Header-only RAII for the Rust-native `Mat`: typed views, direct buffer writes, clone/CoW and `Packet` conversion through `LamFlowMat`. | No |
| [`gpu_buffer.h`](https://github.com/lamflow/lamflow/blob/main/lamflow/include/lamflow/gpu_buffer.h) / [`gpu_buffer.hpp`](https://github.com/lamflow/lamflow/blob/main/lamflow/include/lamflow/gpu_buffer.hpp) | Cross-plugin zero-copy GPU tensor contract (`lamflow.gpu.Buffer`: `VkBuffer`, `DMA-BUF`, `AHardwareBuffer`, `IOSurface`, `cl_mem`). | Additive contract |
| [`opencv.hpp`](https://github.com/lamflow/lamflow/blob/main/lamflow/adapters/opencv/include/lamflow/opencv.hpp) | Optional OpenCV adapter: `LamFlowBuffer` ↔ `cv::Mat` interop. | No |
| [`flow_platform_log.hpp`](https://github.com/lamflow/lamflow/blob/main/lamflow/include/lamflow/flow_platform_log.hpp) | Bridge engine logs to logcat / os_log / HiLog in one call. | No |

You can write both hosts and kernels against raw `flow.h` if you prefer; `flow.hpp` exists so you
do not have to hand-write function-pointer vtables.

## Getting the library

Each tagged release ships per-platform SDK archives — Linux x86_64 / aarch64, macOS arm64,
Windows x64, iOS arm64, Android arm64 (plus Android Prefab AAR and Apple `CLamFlow.xcframework`):

```text
lamflow-v0.11.0-linux-x86_64/
├── include/lamflow/   flow.h · flow.hpp · plugin.h · plugin.hpp · mat.hpp · gpu_buffer.{h,hpp} · flow_platform_log.hpp
└── lib/              liblamflow_core.a · liblamflow_kernels.a · liblamflow.so
```

Prefer the installed `lamflow::kernels` target when the host needs bundled kernels. It carries
the core archive, base/image kernel archive, system libraries, and the platform-specific option
that preserves every static kernel registrar. `lamflow::lamflow` is core-only:

```cmake
find_package(lamflow REQUIRED)
target_link_libraries(my_host PRIVATE lamflow::kernels)
```

When invoking the linker directly, retain the entire kernels archive explicitly:

```bash
# Linux / ELF
g++ -std=c++17 -Iinclude my_host.cc \
  -Wl,--whole-archive lib/liblamflow_kernels.a -Wl,--no-whole-archive \
  lib/liblamflow_core.a -lpthread -ldl -lm -o my_host

# macOS / iOS
clang++ -std=c++17 -Iinclude my_host.cc \
  -Wl,-force_load,lib/liblamflow_kernels.a lib/liblamflow_core.a \
  -lpthread -o my_host

# MSVC
cl /std:c++17 /Iinclude my_host.cc lib\lamflow_kernels.lib \
  lib\lamflow_core_static.lib /link /WHOLEARCHIVE:lib\lamflow_kernels.lib
```

### With CMake

Building from the repository installs a `find_package` config:

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build
cmake --install build --prefix /opt/lamflow
```

Consumers then need only:

```cmake
find_package(lamflow REQUIRED)
target_link_libraries(my_app PRIVATE lamflow::kernels) # core + static bundled base/image kernels
# target_link_libraries(my_app PRIVATE lamflow::lamflow) # core only
```

The imported target carries the include directory, the static library, and the system libraries it
needs, so nothing else has to be spelled out.

### Building the library directly

```bash
cd lamflow/core
cmake -B build -DCMAKE_BUILD_TYPE=Release \
  -DLAMFLOW_BUILD_SHARED_LIBS=ON
cmake --build build
# → build/liblamflow_core.so + build/liblamflow.so; headers are in lamflow/include/lamflow
```

The core Cargo crate never compiles C++. The root CMake build always builds the bundled
base/image kernel archive as `liblamflow_kernels.a`; CLI and Python hosts load the equivalent
`liblamflow_cpp_plugin` instead. Enable `LAMFLOW_BUILD_FFMPEG_PLUGINS=ON` to build the optional
audio/video kernels as plugins against FFmpeg development libraries installed on the build host.

## ABI version checking

```c
#if 0 /* illustrative */
#define LAMFLOW_ABI_VERSION 6u
#endif
uint32_t lamflow_abi_version(void);
```

When you **dynamically** link, a header/library version mismatch silently corrupts struct layouts.
Check it at startup:

```c
if (lamflow_abi_version() != LAMFLOW_ABI_VERSION) {
  fprintf(stderr, "ABI mismatch: lib=%u header=%u\n", lamflow_abi_version(), LAMFLOW_ABI_VERSION);
  return 1;
}
```

`lamflow_graph_new()` also verifies it internally and returns `NULL` on mismatch.

## Conventions

Four rules govern the whole ABI:

1. Functions returning `LamFlowStatus` return `0` (`LAMFLOW_OK`) on success.
2. A `const char*` you pass **in** is only read for the duration of the call; the engine copies
   whatever it needs to keep.
3. A `const char*` returned **to** you is owned by the engine. Never `free` it. Lifetimes are noted
   per function — most are valid as long as the graph is.
4. `LamFlowContext*` and `LamFlowContract*` are valid **only inside the callback that received them**.
   Never store them.

### Status codes

| Code | Value | Meaning |
|---|---|---|
| `LAMFLOW_OK` | 0 | success |
| `LAMFLOW_ERR_INVALID_ARG` | 1 | illegal config or argument (undefined port name, invalid topology) |
| `LAMFLOW_ERR_NOT_FOUND` | 2 | name lookup failed (kernel not registered, no such port) |
| `LAMFLOW_ERR_KERNEL` | 3 | a kernel callback returned failure or threw |
| `LAMFLOW_ERR_PANIC` | 4 | caught by the engine's `catch_unwind` backstop |
| `LAMFLOW_ERR_WOULD_BLOCK` | 5 | non-blocking call: queue full, or nothing available |
| `LAMFLOW_ERR_TIMEOUT` | 6 | a call with a timeout timed out |
| `LAMFLOW_ERR_CANCELLED` | 7 | the graph was cancelled |
| `LAMFLOW_ERR_CLOSED` | 8 | port already closed, or graph already terminated |
| `LAMFLOW_ERR_ABI` | 9 | ABI version mismatch |
| `LAMFLOW_ERR_UNSUPPORTED` | 10 | the config used a feature this version does not implement |
| `LAMFLOW_ERR_STATE` | 11 | the graph's state forbids this operation (start twice, send before start) |

`LAMFLOW_ERR_UNSUPPORTED` is deliberate: configuration asking for something unimplemented is
**rejected loudly** instead of silently ignored. Quietly doing less than the config asked for is the
one failure mode you cannot debug from the outside.

```c
const char* lamflow_last_error(void);              /* thread-local */
const char* lamflow_graph_last_error(LamFlowGraph*); /* per graph */
```

`lamflow_last_error()` is **thread-local and only valid until this thread's next `lamflow_*` call**.
Read it only after you have seen a non-zero status or a `NULL` handle — the success path does not
promise to clear it.

## Host lifecycle

The order matters in two places: kernels must be registered before `init`, and pollers must be
attached before `start`.

```c
#include <cstdio>
#include "lamflow/flow.h"

static const char* kConfig = R"(
nodes:
  - name: "node1"
    kernel: "PassThroughKernel"
    input_ports: ["input1"]
    output_ports: ["mid"]
  - name: "node2"
    kernel: "PassThroughKernel"
    input_ports: ["mid"]
    output_ports: ["output2"]
input_ports: ["input1"]
output_ports: ["output2"]
)";

#define CHECK(expr)                                                                \
  do {                                                                             \
    LamFlowStatus st_ = (expr);                                                     \
    if (st_ != LAMFLOW_OK) {                                                        \
      fprintf(stderr, "%s failed: %d (%s)\n", #expr, st_, lamflow_last_error());    \
      return 1;                                                                    \
    }                                                                              \
  } while (0)

int main(void) {
  if (lamflow_abi_version() != LAMFLOW_ABI_VERSION) return 1;

  LamFlowGraph* graph = lamflow_graph_new();
  if (!graph) { fprintf(stderr, "%s\n", lamflow_last_error()); return 1; }

  CHECK(lamflow_graph_init_from_yaml(graph, kConfig));

  LamFlowPoller* poller = lamflow_graph_add_poller(graph, "output2");  /* before start */
  if (!poller) { fprintf(stderr, "%s\n", lamflow_last_error()); return 1; }

  CHECK(lamflow_graph_start(graph));

  LamFlowInput* in = lamflow_graph_input(graph, "input1");   /* handle: no per-packet lookup */

  for (int i = 0; i < 10; ++i) {
    CHECK(lamflow_input_send(in, lamflow_packet_from_i64(i, i)));

    LamFlowPacket out{};
    LamFlowStatus poll_status = lamflow_poller_next_status(poller, &out);
    if (poll_status == LAMFLOW_ERR_CLOSED) break;          /* normal stream end */
    if (poll_status != LAMFLOW_OK) {
      fprintf(stderr, "poller failed: %s\n", lamflow_last_error());
      break;
    }
    int64_t v = 0;
    if (lamflow_packet_as_i64(&out, &v)) printf("out: %lld\n", (long long)v);
    lamflow_packet_drop(&out);                              /* transferred to you — must drop */
  }

  lamflow_graph_close_all_inputs(graph);
  CHECK(lamflow_graph_wait_done(graph));

  lamflow_input_free(in);
  lamflow_poller_free(poller);
  lamflow_graph_free(graph);
  return 0;
}
```

Construction and control:

```c
LamFlowGraph* lamflow_graph_new(void);
LamFlowStatus lamflow_graph_init_from_yaml(LamFlowGraph*, const char* yaml);
LamFlowStatus lamflow_graph_init_from_yaml_file(LamFlowGraph*, const char* path);
LamFlowStatus lamflow_graph_start(LamFlowGraph*);
LamFlowStatus lamflow_graph_reset(LamFlowGraph*);
LamFlowStatus lamflow_graph_shutdown(LamFlowGraph*);
void         lamflow_graph_free(LamFlowGraph*);
```

`init_from_yaml_file` is the one that supports `include:`, because relative paths can only be
resolved against a real file.

Feeding input — the handle form avoids a name lookup per packet. The handle is caller-owned and
keeps the engine alive; release it with `lamflow_input_free`, even if the graph was freed first:

```c
LamFlowInput*  lamflow_graph_input(LamFlowGraph*, const char* port);
LamFlowStatus  lamflow_input_send(LamFlowInput*, LamFlowPacket pkt);      /* blocks at the watermark */
LamFlowStatus  lamflow_input_try_send(LamFlowInput*, LamFlowPacket pkt);  /* WOULD_BLOCK if full */
void          lamflow_input_close(LamFlowInput*);
void          lamflow_input_free(LamFlowInput*);

LamFlowStatus  lamflow_graph_add_packet(LamFlowGraph*, const char* port, LamFlowPacket pkt); /* by name */
LamFlowStatus  lamflow_graph_close_input(LamFlowGraph*, const char* port);
void          lamflow_graph_close_all_inputs(LamFlowGraph*);
```

Graph input ports are the **only** place the engine applies back-pressure. Internal edges are
unbounded by design: putting a hard bound on them would deadlock a legitimate fan-out-then-join
DAG. Memory is instead constrained by per-port `input_queues` (cooperative `block` on internal edges or lossy `drop_oldest` / `drop_newest` / `latest` on any forward port) and the global watermarks.

Termination is: close the inputs, then wait for the pipeline to drain.

```c
void         lamflow_graph_cancel(LamFlowGraph*);
LamFlowStatus lamflow_graph_wait_done(LamFlowGraph*);
LamFlowStatus lamflow_graph_wait_done_timeout(LamFlowGraph*, int64_t timeout_ms);
LamFlowStatus lamflow_graph_wait_until_idle(LamFlowGraph*);
LamFlowStatus lamflow_graph_wait_until_idle_timeout(LamFlowGraph*, int64_t timeout_ms);
void         lamflow_graph_pause(LamFlowGraph*);
void         lamflow_graph_resume(LamFlowGraph*);
```

`cancel` is cooperative. The engine has no way to preempt a kernel that is already running — see
[Observability](#observability) for how to find out which node is stuck. The first claimed
Normal/Error/Cancelled termination is immutable: a late cancellation cannot replace an earlier normal
or error result, and `wait_done` returns that claimed result. `pause` / `resume` are no-ops during
start/reset/shutdown transitions, so an old run's control cannot leak into the next run.

`lamflow_graph_shutdown` returns `LAMFLOW_OK` on success, `LAMFLOW_ERR_KERNEL` when the cleanup report
contains EndRun/Shutdown failures (recording the first cleanup failure in `lamflow_last_error()`
while `lamflow_graph_cleanup_report_json()` retains every failure), or the lifecycle error code when
shutdown cannot proceed (also with details in `lamflow_last_error()`).

The C++ RAII wrapper keeps `start()` explicit: pollers, observers and side packets must be attached
before kernel `Initialize()` / `BeginRun()` callbacks and source scheduling begin. It also provides two unambiguous
convenience methods:

```cpp
graph.finish();  // normal completion: close all graph inputs, then drain and wait
graph.stop();    // forced completion: cancel, then wait; requested cancellation counts as success
```

If an `Initialize()` or `BeginRun()` callback or its output validation fails, the graph performs
best-effort EndRun/Shutdown cleanup and subsequent `start()` calls return the original fatal
error without rerunning callbacks. Create a new graph after correcting the cause. A missing
required side packet is checked before callbacks run, so it can be supplied before retrying
`start()`. A graph cancelled before startup is also rejected before invoking lifecycle callbacks.
EndRun and Shutdown failures are reported separately through `cleanup_report_json()` and do not
replace the primary run result.

Use `finish()` when the input stream is complete and every queued packet must be processed. Use
`stop()` when abandoning the run. Both may block until a currently executing kernel returns;
cancellation is cooperative and cannot preempt user code.

### Taking output: pull or push

```c
/* pull */
LamFlowPoller* lamflow_graph_add_poller(LamFlowGraph*, const char* port);
LamFlowPoller* lamflow_graph_add_poller_ex(LamFlowGraph*, const char* port, bool observe_timestamp_bounds);
LamFlowPoller* lamflow_graph_add_poller_bounded(
    LamFlowGraph*, const char* port, size_t capacity, int overflow_policy);
LamFlowStatus  lamflow_poller_next_status(LamFlowPoller*, LamFlowPacket* out); /* blocking */
LamFlowStatus  lamflow_poller_try_next_status(LamFlowPoller*, LamFlowPacket* out); /* non-blocking */
LamFlowStatus  lamflow_poller_next_timeout(LamFlowPoller*, LamFlowPacket* out, int64_t timeout_ms);
uint64_t      lamflow_poller_dropped_count(LamFlowPoller*);
void          lamflow_poller_free(LamFlowPoller*);

/* push */
LamFlowStatus lamflow_graph_observe(LamFlowGraph*, const char* port,
                                  void (*cb)(void* user, LamFlowPacket pkt), void* user);
LamFlowStatus lamflow_graph_observe_ex(LamFlowGraph*, const char* port, bool observe_timestamp_bounds,
                                     void (*cb)(void* user, LamFlowPacket pkt), void* user);
```

Every poller receive call requires an **empty** output slot: `payload`, `owner`, and `drop_fn` must be null/None. In C, use `LamFlowPacket out = {0};`; in C++, use `LamFlowPacket out{};`. A non-empty slot returns `LAMFLOW_ERR_INVALID_ARG` without waiting, dequeuing, dropping, or modifying anything. `timestamp` and `type_id` are ignored when checking emptiness. Drop a received packet before reusing its slot.

A packet from a poller is **transferred** to you — you must `lamflow_packet_drop` it. A packet handed
to an observer callback is **borrowed** — you must not. The observer runs on whichever thread
dispatched the packet, possibly a pool thread, so it must be thread-safe. Callbacks may request
input closure, including closing all inputs: when the callback is dispatching a graph input,
closure of any busy input is deferred until its accepted packet has finished dispatching.
Other graph reentry from observers is unsupported; perform blocking waits outside callbacks.

There is no observer-unregister operation. `lamflow_graph_reset` preserves registrations, so a later
run may invoke the same callback again. Keep the callback code (including its containing dynamic
module) and the storage referenced by `user` alive until the graph is finally freed. Before
`lamflow_graph_free` returns, the engine stops admitting observer callbacks, waits for callbacks
already executing, and destroys the registrations. Only after `lamflow_graph_free` returns may the
host unload the callback module or release/reuse `user`. `lamflow_graph_shutdown` performs final
kernel shutdown but does not remove observer registrations; free the graph before reclaiming the
callback or `user` after shutdown. Retaining Input or Poller handles does not extend this lifetime
and does not re-enable callbacks after teardown.

Pass `observe_timestamp_bounds=true` to either `_ex` function to also receive timestamp-bound
events. A bound event is an empty packet (`payload == NULL`) whose `timestamp` means no later data
packet on that output can have a timestamp below that value. Bounds are monotonic, follow the data
they cover, and finish with `LAMFLOW_TS_DONE` when the output closes. The default APIs continue to
deliver data packets only. Bound events are available on the unbounded `_ex` poller; bounded
pollers remain data-only so overflow policies such as `LATEST` cannot replace data with metadata.

```c
LamFlowPoller* events = lamflow_graph_add_poller_ex(graph, "out", true);
LamFlowPacket event{};
while (lamflow_poller_next_status(events, &event) == LAMFLOW_OK) {
  if (event.payload == NULL) {
    printf("timestamp bound advanced to %lld\n", (long long)event.timestamp);
  } else {
    /* consume data */
  }
  lamflow_packet_drop(&event);
}
```

Poller queues contribute to the graph's packet watermark and packet/byte diagnostic counters.
`lamflow_graph_add_poller` creates an unbounded poller. A bounded Poller supports:

| Policy | Behavior at capacity |
|---|---|
| `LAMFLOW_POLLER_BLOCK` | lossless; waits until another thread drains the Poller |
| `LAMFLOW_POLLER_DROP_OLDEST` | drops the oldest queued packet |
| `LAMFLOW_POLLER_DROP_NEWEST` | rejects the incoming packet |
| `LAMFLOW_POLLER_LATEST` | capacity must be 1; retains only the newest packet |

Lossy policies increment `lamflow_poller_dropped_count`. Freeing a Poller unregisters its
subscription and releases any packets still queued in it.

A node that declares no `executor` runs on the **default executor** — a thread pool sized to the
CPU count, which the engine creates for you. That is why the example above makes progress with no
`executors:` block at all.

The default executor is **engine-owned and not configurable** — `default` is a reserved name in
`executors`. Everything you declare there is your own executor and must be named. So if you want the
older behaviour (zero concurrency, deterministic order, Python kernels free of GIL contention),
declare a `DelegatingExecutor` and point the nodes at it:

```yaml
executors:
  - { name: "host", type: "DelegatingExecutor" }
nodes:
  - { name: draw, kernel: Overlay, executor: "host" }
```

A delegating executor owns no threads, so its tasks are only pumped while a host thread is inside a
blocking call such as `lamflow_poller_next_status` or `lamflow_graph_wait_done`, or calls
`lamflow_graph_pump_step` / `lamflow_graph_pump_steps`. Delegated tasks are serialized per graph even if several host threads
enter concurrently, and multiple delegating executors are pumped fairly. Send without ever
entering the engine and those nodes will not advance.

Event-loop hosts should install `lamflow_graph_set_wakeup_callback`. The callback may run on any
engine thread, so it must only post a lightweight event (`QMetaObject::invokeMethod`,
`uv_async_send`, etc.). On the event-loop thread, call `lamflow_graph_pump_step` until it returns
false. Wakeups are coalesced and re-arm after the queue is drained.

A graph has only **one** callback slot — installing again replaces the previous callback — and the
notification is graph-global: it says "something progressed", not which port emitted or which queue
freed a slot. If several parts of your host need waking, have one owner install the callback and
broadcast to them, each re-checking its own condition. Installing a second callback from elsewhere
silently displaces the first, and the symptom is a graph that quietly stops advancing.

Before writing that broadcaster, check whether you need the slot at all. To consume output, use
`lamflow_graph_observe` — it already accepts several subscribers per port and is a separate mechanism
that leaves this slot alone. The trade is its own constraints: register it before
`lamflow_graph_start`, it **cannot be unregistered** afterwards, and the callback runs inline on the
dispatching worker thread with a borrowed packet. Reserve the wakeup slot for what has no dedicated
subscription API — waiting for the run to finish, or for an input queue to drain.

```cpp
struct LoopWake {
  LamFlowGraph* graph;
  MyEventLoop* loop;
};

LoopWake wake{graph, &loop};
lamflow_graph_set_wakeup_callback(graph, [](void* user) {
  auto* wake = static_cast<LoopWake*>(user);
  wake->loop->Post([wake] {
    while (lamflow_graph_pump_step(wake->graph)) {}
  });
}, &wake);
```

### Reset and re-run

```c
LamFlowStatus lamflow_graph_reset(LamFlowGraph*);
```

After a graph has terminated, `reset` returns it to a startable state while **keeping initialized
kernel instances alive** — so a one-off cost such as loading a model is not paid again on the next
run. The next run executes BeginRun/EndRun without rerunning Initialize. It requires the graph to be terminated and idle; calling it on a running graph returns
`LAMFLOW_ERR_STATE`.

## Packets and ownership

```c
typedef struct {
  void* payload;                  /* the data; treated as immutable and shared */
  uint64_t type_id;               /* type tag */
  int64_t timestamp;
  void* owner;                    /* engine-internal reference handle; NULL = unowned */
  void (*drop_fn)(void* payload); /* engine calls this once when the refcount hits zero */
} LamFlowPacket;
```

**This is the section that prevents leaks and double frees.** A `LamFlowPacket` reaches you in one of
three forms, and what you must do differs in each:

| Form | Where it comes from | Your obligation |
|---|---|---|
| **Host-created** (`owner == NULL`) | you filled the struct in yourself, or a `lamflow_packet_from_*` constructor | the engine adopts it when you submit it; if you never submit it, `lamflow_packet_drop` it |
| **Borrowed** | `lamflow_ctx_input`, `lamflow_ctx_input_at`, `lamflow_ctx_side_packet`, an observer callback argument | **never** drop it or let it outlive the callback/Context; clone it before transferring ownership |
| **Transferred** | `lamflow_poller_next_status`, `_try_next_status`, `_next_timeout`, `lamflow_kernel_runner_try_next`, `lamflow_ctx_take_input`, `lamflow_ctx_take_input_at`, `lamflow_packet_clone` | you **must** `lamflow_packet_drop` it, or it leaks |

A borrowed packet must **not** be passed directly to an ownership-consuming C API such as
`lamflow_input_send`, `lamflow_input_try_send`, `lamflow_graph_add_packet`,
`lamflow_graph_set_side_packet`, `lamflow_kernel_runner_add_input`,
`lamflow_kernel_runner_set_side_packet`, or `lamflow_ctx_emit`. Call `lamflow_packet_clone` first and
transfer the owned clone; the original borrowed handle remains valid only for its documented
callback/Context lifetime. The C++ `flow.hpp` facade is different: `Packet::release` retains a
borrowed payload automatically before transfer, so C++ callers do not need an explicit clone.

Under the `batch` policy, `input` / `input_is_empty` / `input_payload` / `take_input` / `forward`
address item zero only. Use `input_at(i, k)` to borrow another item, `take_input_at(i, k)` to
transfer it (the remaining items keep their order), and `forward_at(i, k, out)` to forward it.

```c
void lamflow_packet_drop(LamFlowPacket* pkt);
```

`drop` handles both owned forms correctly: with `owner != NULL` it returns the engine reference (the
engine calls `drop_fn` when the count reaches zero); with `owner == NULL` it calls `drop_fn`
directly. It zeroes the struct before invoking any release callback, so a callback that reenters
`lamflow_packet_drop` observes an empty packet and calling `drop` twice is safe.

A packet with `payload == NULL` is an empty packet — legal, and used to carry a pure timestamp.

Constructing a packet by hand is a matter of filling the five fields:

```c
static LamFlowPacket MakeInt(int value, int64_t ts) {
  LamFlowPacket p;
  p.payload = new int(value);
  p.type_id = 0;                                        /* 0 = don't declare a type */
  p.timestamp = ts;
  p.owner = nullptr;                                    /* host-created */
  p.drop_fn = [](void* q) { delete static_cast<int*>(q); };
  return p;
}
```

### Built-in payload types

These exist so packets can cross a language boundary. The engine gives them **no privileges** — it
still never interprets a payload; they are simply a memory convention both sides understand.

| Constant | Value | Payload |
|---|---|---|
| `LAMFLOW_TYPE_NONE` | 0 | no type declared, checking skipped |
| `LAMFLOW_TYPE_BYTES` | 1 | one-dimensional byte block |
| `LAMFLOW_TYPE_I64` | 2 | `int64_t` |
| `LAMFLOW_TYPE_F64` | 3 | `double` |
| `LAMFLOW_TYPE_BOOL` | 4 | `bool` |
| `LAMFLOW_TYPE_STR` | 5 | NUL-terminated UTF-8 |
| `LAMFLOW_TYPE_BUFFER` | 6 | N-dimensional strided buffer, see `LamFlowBuffer` |
| `LAMFLOW_TYPE_HOST_OBJECT` | 7 | reserved, **not enabled** in this version |

```c
LamFlowPacket lamflow_packet_from_bytes(const void* data, size_t len, int64_t ts);
LamFlowPacket lamflow_packet_from_i64(int64_t value, int64_t ts);
LamFlowPacket lamflow_packet_from_f64(double value, int64_t ts);
LamFlowPacket lamflow_packet_from_bool(bool value, int64_t ts);
LamFlowPacket lamflow_packet_from_str(const char* utf8, int64_t ts);

bool lamflow_packet_as_bytes(const LamFlowPacket*, const void** data, size_t* len);
bool lamflow_packet_as_i64(const LamFlowPacket*, int64_t* out);
bool lamflow_packet_as_f64(const LamFlowPacket*, double* out);
bool lamflow_packet_as_bool(const LamFlowPacket*, bool* out);
bool lamflow_packet_as_str(const LamFlowPacket*, const char** out);
```

The `as_*` accessors require non-null packet and output pointers (`as_bytes` requires both `data`
and `len`). They return `false` and set a useful last error on a null pointer, type mismatch, or
empty packet, leaving output arguments unchanged on failure. Returned pointers stay valid as long
as the packet does.

The `lamflow_packet_metadata_*` getters likewise return `false` for a missing key or type mismatch.
They also require a non-NULL output pointer: passing NULL returns `false`, leaves the caller's
output untouched, and reports the failure through `lamflow_last_error()`. Use
`lamflow_packet_has_metadata` when only key existence matters.

**Why cross-language kernels are restricted to these.** An arbitrary C++ object is an opaque pointer
to a Python or Rust kernel — it cannot be read, and the mistake only shows up at runtime, in a graph
that type-checked fine. A C++ kernel may pass any registered type to another C++ kernel; but the
moment a payload might cross into another language, use a built-in type — `BUFFER` for arrays and
images, or `STR` carrying JSON for structured data.

### Buffers

```c
#define LAMFLOW_MAX_DIMS 8

typedef struct {
  void* data;
  int64_t shape[LAMFLOW_MAX_DIMS];
  int64_t strides[LAMFLOW_MAX_DIMS];   /* in BYTES */
  int32_t ndim;                       /* 1..LAMFLOW_MAX_DIMS */
  int32_t dtype;                      /* LAMFLOW_DTYPE_* */
  uint32_t flags;                     /* LAMFLOW_BUF_FLAG_* */
  int32_t device;                     /* LAMFLOW_DEVICE_CPU */
  int64_t reserved[2];                /* zero it */
} LamFlowBuffer;
```

One N-dimensional descriptor covers images, tensors and audio, with semantics aligned to the numpy
buffer protocol — rather than separate IMAGE / TENSOR / AUDIO types.

dtypes: `U8`=0, `I8`=1, `U16`=2, `I16`=3, `I32`=4, `I64`=5, `F16`=6, `F32`=7, `F64`=8, with
`size_t lamflow_dtype_size(int32_t dtype)` returning 0 for an unknown value.
`LAMFLOW_BUF_FLAG_READONLY` is set on views obtained from `lamflow_packet_as_buffer`.

**Always zero the struct before filling it** (`LamFlowBuffer b{};` in C++, `memset` in C). The
`reserved` fields are a one-time allowance for future growth — most likely describing non-CPU memory
— so that adding a field does not change `sizeof` and does not break existing binaries.

`lamflow_packet_from_buffer` currently accepts CPU memory only. Before reading `data`, it rejects an
out-of-range `ndim`, unknown dtype or flag bits, non-zero reserved fields, non-zero unused
shape/stride entries, null data for a non-empty view, and layouts whose
address calculations overflow. Negative strides and non-contiguous CPU views remain supported.

```c
LamFlowPacket lamflow_packet_new_buffer(int32_t ndim, const int64_t* shape, int32_t dtype,
                                      int64_t ts, LamFlowBuffer* out);
LamFlowPacket lamflow_packet_from_buffer(const LamFlowBuffer* src, int64_t ts); /* copies */
LamFlowPacket lamflow_packet_adopt_buffer(const LamFlowBuffer* src, int64_t ts,
                                        LamFlowBufferReleaseFn release_fn,
                                        void* user_data); /* zero-copy ownership transfer */
bool         lamflow_packet_as_buffer(const LamFlowPacket*, LamFlowBuffer* out); /* read-only view */
```

Use `lamflow_packet_adopt_buffer` when an allocator, decoder, camera SDK or tensor runtime already
owns a CPU allocation that should enter the graph without copying. On success, the packet stores the
descriptor by value and calls `release_fn(user_data)` exactly once when its final clone is released.
The callback may run on an engine worker thread. On failure no ownership is transferred.

Adopted buffers preserve non-contiguous, negative and zero strides. A writable, exclusively owned
adopted buffer remains zero-copy through `lamflow_packet_make_mutable_buffer`; a read-only or shared
buffer is copied into packed engine storage before mutation. `BufferTryElementCount` validates
`ndim`, non-negative dimensions and multiplication overflow before returning a count;
`BufferElementCount` returns 0 for an invalid layout. `BufferIsContiguous` performs the same shape
validation and rejects stride arithmetic overflow rather than wrapping.

### Typed matrices

`Mat` is the Rust-native typed API over a `BUFFER` payload, not a new packet type. The first version
supports CPU 2D `[H,W]` and 3D HWC `[H,W,C]` layouts, positive-stride ROIs, clone/CoW and
`Packet` conversion. Rust owns the storage and lifetime; C and C++ access it through an opaque
`LamFlowMat` handle plus the existing `LamFlowBuffer` descriptor. The default engine and CLI do not
depend on OpenCV, FFmpeg or any image codec.

```cpp
#include <lamflow/mat.hpp>

int64_t shape[] = {2, 3, 3};
lamflow::Mat image = lamflow::Mat::New(3, shape, LAMFLOW_DTYPE_U8);
{
  auto view = image.MutableView();
  auto* bytes = static_cast<uint8_t*>(view.data());
  // Write directly into the Rust-owned allocation through view.data().
  bytes[0] = 255;
}
lamflow::Packet packet = image.ToPacket(); // type_id == LAMFLOW_TYPE_BUFFER
```

`Mat::View` and `Mat::MutableView` are lightweight, non-owning views. A read-only view is valid
until the Mat is mutated or destroyed. A mutable view is an **exclusive borrow**: while it is live,
do not clone, convert, free, read, mutate, or otherwise access the same Mat, and do not let the
view outlive the Mat. In particular, cloning while a mutable view is live is forbidden, even
though ordinary clones share storage until the next mutation. Finish all writes and end the view's
lifetime first. This sequence is forbidden:

```cpp
auto view = image.MutableView();
auto copy = image.Clone(); // wrong: clone while exclusive mutable view is live
```

Finish the view first, then clone:

```cpp
{
  auto view = image.MutableView();
  auto* bytes = static_cast<uint8_t*>(view.data());
  bytes[0] = 255;
} // exclusive borrow ends here
lamflow::Mat copy = image.Clone(); // valid: later mutation of either Mat triggers CoW
```

The C ABI has the same exclusive-borrow contract for `lamflow_mat_make_mutable_buffer`. Internally,
adopted read-only or shared storage may be released while copy-on-write detaches the Mat. If that
`release_fn` reenters the same Mat handle, clone/read/mutable/to-packet calls fail safely. A reentrant
`lamflow_mat_free` is a documented no-op: it neither destroys the handle nor schedules its destruction.
The handle remains usable after `lamflow_mat_make_mutable_buffer` returns, and the caller must issue a
second `lamflow_mat_free` after the operation returns and any returned view is no longer used. This
reentrancy protection does not relax the caller's obligation to end an external mutable view before
any other Mat access.

`Mat::FromPacket` consumes an engine-owned `BUFFER` packet and releases it before throwing on
failure; the underlying C function leaves the raw packet owned by its caller until conversion
succeeds. The equivalent C functions are:

```c
LamFlowMat* lamflow_mat_new(int32_t ndim, const int64_t* shape, int32_t dtype);
LamFlowMat* lamflow_mat_from_packet(LamFlowPacket* pkt); /* consumes only on success */
LamFlowMat* lamflow_mat_clone(const LamFlowMat* mat);
void       lamflow_mat_free(LamFlowMat* mat);
LamFlowStatus lamflow_mat_as_buffer(const LamFlowMat* mat, LamFlowBuffer* out);
LamFlowStatus lamflow_mat_make_mutable_buffer(LamFlowMat* mat, LamFlowBuffer* out);
LamFlowPacket lamflow_mat_to_packet(LamFlowMat* mat); /* consumes mat */
```

A C++ image decoder can fill a `MutableView` directly, avoiding an intermediate `cv::Mat`. The
optional OpenCV adapter remains available when an application already uses `cv::Mat`.

### Copy-on-write

```c
LamFlowPacket lamflow_packet_clone(const LamFlowPacket* pkt);   /* refcount++, no data copy */
LamFlowStatus lamflow_packet_make_mutable_buffer(LamFlowPacket* pkt, LamFlowBuffer* out);
LamFlowStatus lamflow_packet_make_mutable_bytes(LamFlowPacket* pkt, void** data, size_t* len);
```

Payloads are immutable and shared; mutation goes through copy-on-write.
`lamflow_packet_make_mutable_buffer` supports only engine-allocated or adopted `BUFFER` payloads;
writable `BYTES` payloads must use `lamflow_packet_make_mutable_bytes`. Other builtin or custom
payloads do not provide a writable `BUFFER` view.

**The rule that makes buffer mutation actually zero-copy: take the input first, then make it
mutable.**

`lamflow_packet_clone` also accepts a structurally empty ownerless packet, preserving its timestamp
and type without taking ownership of any allocation. An ownerless packet that still carries a
payload or a release callback is foreign and cannot be cloned.

Both mutable functions validate every required output pointer before changing packet ownership and
leave outputs untouched on failure. During copy-on-write, an adopted buffer's release callback runs
only after the mutable packet handle has been detached, so the callback may re-enter the same packet
handle and observe it as temporarily empty. The original or copied packet is restored on success or
failure; any different value inserted by the callback is released during restoration.

```cpp
lamflow::Packet p = cc.TakeInput(0);      // now the sole reference
LamFlowBuffer buf{};
if (p.MakeMutableBuffer(&buf) != LAMFLOW_OK) return cc.Fail("input 0 is not a buffer");
// ... write through buf.data in place, no copy ...
cc.Emit(0, std::move(p));
```

If you merely *borrow* the input with `Input(0)`, the context still holds a reference, the packet is
shared, and `MakeMutable*` is obliged to copy. In a linear pipeline `TakeInput` keeps the whole chain
copy-free; when a packet is genuinely fanned out to several consumers, the copy happens then — which
is exactly what stops one branch from corrupting another.

## C++ RAII host API

Include `lamflow/flow.hpp` when the host itself should own a graph. `Graph`, `Input`, `Poller`, and
`Packet` are move-only wrappers: constructors acquire an engine handle and destructors release it,
including during exception unwinding.

```cpp
#include "lamflow/flow.hpp"

lamflow::Graph graph = lamflow::Graph::from_yaml(yaml);
lamflow::Poller poller = graph.add_poller("out");
lamflow::Input input = graph.input("in");

if (!graph.start().ok()) throw std::runtime_error(graph.last_error());
if (!input.send(lamflow::Packet::FromI64(42).At(1)).ok())
  throw std::runtime_error(graph.last_error());

if (auto packet = poller.next_timeout(100)) {
  int64_t value = 0;
  packet->AsI64(&value);
}
input.close();
graph.wait_done();
```

The `Graph` constructor checks `lamflow_abi_version()` against `LAMFLOW_ABI_VERSION` before creating
the handle. `input()` and `add_poller*()` intentionally are non-`const`: both register or create
graph-owned handles. `try_send(Packet)` returns `true` only when accepted; `false` means
`LAMFLOW_ERR_WOULD_BLOCK` and the packet has already been consumed/dropped by the C ABI, so it cannot
be retried. Other failures throw with the engine's last-error text. `Poller::next_timeout(ms)` returns
an empty `std::optional` on timeout or closed output and throws for other errors.

## Writing a kernel with `flow.hpp`

Implement `Process`; `Initialize`, `BeginRun`, `EndRun`, and `Shutdown` are optional. A static
`GetContract` is picked up automatically if you provide one. Initialize runs once per Graph
instance, BeginRun/EndRun run once per generation, and Shutdown runs once during final teardown.

`Initialize` and `BeginRun` may emit packets with explicit legal stream timestamps or set output
timestamp bounds; `EndRun` may emit final packets while downstream nodes are still active. The
graph validates every callback's outputs before publication. Initialization output is emitted
only once; BeginRun/EndRun output is emitted for each run and obeys internal queue capacity.
`KernelRunner` follows the same contract, including implicit Initialize/BeginRun when needed.
Its `try_next` queue can return Initialize output once, then BeginRun/Process/EndRun output in run
order. Queued output may remain available across run boundaries; Shutdown output is discarded.
The raw C `lamflow_kernel_runner_try_next` output pointer must be non-NULL and point to an
initialized, structurally empty `LamFlowPacket` (`payload == NULL`, `owner == NULL`,
`drop_fn == NULL`; for example, `LamFlowPacket out = {0};`). Passing `NULL` or a non-empty slot
returns `LAMFLOW_ERR_INVALID_ARG` without modifying or releasing the old packet and without consuming
the next queued output; timestamp/type metadata alone does not make a slot non-empty.
Resetting a graph keeps initialized instances and runs BeginRun/EndRun again without rerunning
Initialize.

KernelRunner retains fatal Initialize/BeginRun callback and output-validation errors: later calls
return the original error. Recreate the runner after correcting the cause. Shutdown is owed exactly
once only after Initialize was attempted, including when that attempt fails; dropping the runner
before Initialize is skipped does not call Shutdown, and Destroy still runs. EndRun/Shutdown failures
are available through `cleanup_report_json()` and never replace the primary error. Side packets
remain available through Shutdown, including after `Context::reset`. Missing required side packets
can be supplied before Initialize.

Before Process, KernelRunner validates input-vector arity before any Initialize/BeginRun callback and
validates the call timestamp plus every present input packet's effective timestamp. An UNSET packet
inherits the legal call timestamp; explicit legal timestamps are preserved. Invalid input is released
without invoking Process, and no monotonicity between valid packets is required. Every input consumed
by Process and any staged output discarded on validation, implicit lifecycle, Process, or output-contract
failure (as well as pending inputs or discarded outputs cleared by `initialize`, `begin_run`, `end_run`,
or `shutdown`) is released only after the C ABI's mutable runner borrow ends, so its drop/release callback
may re-enter the same runner. After Shutdown, `add_input` and `set_side_packet` return a State error;
repeated Shutdown is idempotent and drops pending inputs even when no run is active.

The C ABI functions `lamflow_kernel_runner_set_side_packet` and `lamflow_kernel_runner_add_input`
consume the supplied packet on every return path, including an invalid runner handle or side-packet
name; callers must not drop it after the call, and must clone any borrowed packet with
`lamflow_packet_clone` first. Both replaced and rejected side packets are released only after the
mutable runner borrow has ended, so their drop/release callbacks may safely re-enter the same
runner.

```cpp
#include "lamflow/flow.hpp"

class ScaleKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSetBuiltin(0, LAMFLOW_TYPE_I64);
    c.OutputSetBuiltin(0, LAMFLOW_TYPE_I64);
  }

  lamflow::Status Initialize(lamflow::Context& cc) override {
    factor_ = cc.OptionI64("factor", 2);
    LAMFLOW_RET_CHECK_MSG(cc, factor_ != 0, "factor must be non-zero");
    return lamflow::Status::Ok();
  }

  lamflow::Status Process(lamflow::Context& cc) override {
    int64_t v = 0;
    LAMFLOW_RET_CHECK(cc, cc.Input(0).AsI64(&v));
    cc.Emit(0, lamflow::Packet::FromI64(v * factor_).At(cc.InputTimestamp()));
    return lamflow::Status::Ok();
  }

 private:
  int64_t factor_ = 2;
};

namespace {
lamflow::KernelRegistration<ScaleKernel> g_scale_registration("ScaleKernel");
}  // namespace
```

`lamflow::RegisterKernel<T>("OtherName")` registers under a different name. The macro forms
`LAMFLOW_REGISTER_KERNEL(T)` and `LAMFLOW_REGISTER_KERNEL_AS(T, "OtherName")` remain available for
third-party kernels; bundled kernels use the function-based form so the same sources build as
static SDK archives and loadable plugins.

> **Static-initialisation caveat.** `KernelRegistration` and `LAMFLOW_REGISTER_KERNEL` declare static registrar objects,
> which an ordinary static-library link may strip when nothing else references its object file.
> `lamflow::kernels` preserves the complete bundled kernel archive automatically
> (`--whole-archive`, `-force_load`, or `/WHOLEARCHIVE`). Apply the equivalent option when
> distributing custom kernels in your own static archive.

### `LAMFLOW_RET_CHECK` — failing with a reason

Only an `int32_t` crosses the ABI, so the failure *text* has to travel a separate channel
(`lamflow_ctx_set_error`). `return Status::Error()` therefore hands the host a code with no
explanation. These macros bind "fail" and "say why" into a single action:

```cpp
LAMFLOW_RET_CHECK(cc, cond);              // "check failed: cond (at file.cc:42)"
LAMFLOW_RET_CHECK_MSG(cc, cond, "why");   // "why (check failed: cond at file.cc:42)"
```

Both stamp in the stringified condition plus `__FILE__:__LINE__`, format into a 256-byte stack
buffer (over-long text is safely truncated), and `return cc.Fail(...)`. They can only be used inside
a function returning `lamflow::Status`.

`cc.Fail(msg)` on its own is the manual equivalent: it records the message and returns
`LAMFLOW_ERR_KERNEL`.

### Exceptions never cross the boundary

The `flow.hpp` adapter wraps every phase in try/catch and funnels `std::exception::what()` into the
context's error message, mirroring the engine's own `catch_unwind` on the Rust side. Throwing from a
kernel is safe; it becomes `LAMFLOW_ERR_KERNEL` with your `what()` text attached. Letting an
exception escape a raw `flow.h` vtable callback, by contrast, is undefined behaviour.

### The sugar classes

**`lamflow::Status`** — `Ok()`, `Error()`, `ok()`, `code()`, and an implicit constructor from
`LamFlowStatus` so `return LAMFLOW_OK;` works.

**`lamflow::Packet`** — move-only RAII around `LamFlowPacket`, so the three ownership forms become
type-safe:

| Member | Purpose |
|---|---|
| `Packet::Make<T>(value)` | wrap any C++ type (allocates, sets `type_id` from `T`) |
| `Packet::Borrow(raw)` / `Packet::Adopt(raw)` | wrap a borrowed / transferred raw packet |
| `Get<T>()` / `TryGet<T>()` / `Is<T>()` | typed access; `TryGet` returns `nullptr` on mismatch |
| `IsEmpty()`, `type_id()`, `Timestamp()` | inspection |
| `At(ts)` | set the timestamp; chains on both lvalues and rvalues |
| `FromBytes` / `FromI64` / `FromF64` / `FromBool` / `FromStr` / `NewBuffer` | built-in constructors |
| `AsBytes` / `AsI64` / `AsF64` / `AsBool` / `AsStr` / `AsBuffer` | built-in accessors |
| `Clone()`, `MakeMutableBuffer()`, `MakeMutableBytes()` | refcount and copy-on-write |
| `release()` | hand the raw packet to the engine; this object stops managing it |

**`lamflow::Contract`** — declare what the ports carry, validated at graph-build time:
`NumInputs`/`NumOutputs`, `InputId(tag, index)`, `InputIndex(name)`, `InputName(i)`,
`InputSetAny(i)`, `InputSet<T>(i)`, `InputSetBuiltin(i, LAMFLOW_TYPE_I64)`,
`RequireSidePacket(name)`, and the `Output*` counterparts. Declaring nothing means the port accepts
any type.

`RequireSidePacket` is worth singling out: a missing side packet becomes an **init-time** error
naming the key, rather than a null dereference on the first frame.

**`lamflow::Kernel`** — `virtual Status Process(Context&) = 0`, plus overridable
`Initialize(Context&)`, `BeginRun(Context&)`, `EndRun(Context&)`, and `Shutdown(Context&)`. Use `cc.TerminationKind()` inside EndRun to distinguish normal completion, error, and cancellation.

## The `Context` API

```cpp
/* inputs */
size_t  NumInputs() const;
Packet  Input(size_t i) const;              // borrowed
Packet  TakeInput(size_t i);                // transferred — needed for zero-copy mutation
size_t  InputCount(size_t i) const;         // batch policy: how many packets this activation
Packet  InputAt(size_t i, size_t k) const;  // batch policy: the k-th
const T* InputPtr<T>(size_t i) const;       // fast path when the type is known
bool    InputIsEmpty(size_t i) const;
bool    InputIsDone(size_t i) const;        // upstream closed and drained
int64_t InputTimestamp() const;             // the aligned timestamp of this activation

/* outputs */
void Emit(size_t i, Packet p);
void Forward(size_t in, size_t out);                  // zero-copy passthrough
void SetNextTimestampBound(size_t i, int64_t bound);  // when producing nothing
void SourceDone() const;                              // source kernels: "I am finished"
void SourceYield(uint64_t delay_ms) const;             // source kernels: release worker, retry later

/* options (from the node's YAML `options:`) */
bool        HasOption(const char* key) const;
int64_t     OptionI64(const char* key, int64_t def = 0) const;
double      OptionF64(const char* key, double def = 0.0) const;
bool        OptionBool(const char* key, bool def = false) const;
const char* OptionStr(const char* key, const char* def = "") const;
LamFlowStatus RequireOption(const char* key, int64_t* out) const;   // also double/bool/const char*
size_t      OptionCount(const char* key) const;
size_t      OptionArray(const char* key, int64_t* out, size_t cap) const;  // also double/const char*
const char* OptionsJson() const;

/* side packets, diagnostics, identity */
bool   HasSidePacket(const char* name) const;
Packet SidePacket(const char* name) const;            // borrowed
void   Log(LamFlowLogLevel, const char*) const;  void LogInfo(...) const;  void LogWarn(...) const;
void   SetError(const char* msg) const;
Status Fail(const char* msg) const;
void   CounterAdd(const char* name, int64_t delta = 1) const;
LamFlowTerminationKind TerminationKind() const;      // normal drain / graph error / cancelled
const char* NodeName() const;  const char* KernelName() const;
```

Option keys support dotted paths, so `OptionI64("roi.x")` reads a nested value. The `RequireOption`
overloads fail loudly with the key name instead of silently substituting a default — prefer them
whenever a missing option means the kernel cannot work.

`SetNextTimestampBound` matters more than it looks: a node that consumes a packet and emits nothing
must advance the downstream bound, or consumers keep waiting for data that will never come.

Legal explicit bounds run from `LAMFLOW_TS_PRE_STREAM` through
`LAMFLOW_TS_ONE_OVER_POST_STREAM`. `UNSET` and `UNSTARTED` do not describe stream progress, and
`DONE` is reserved for actual edge closure. A bound cannot precede data already staged on that output,
and after setting a bound the kernel cannot emit an earlier packet. Duplicate or non-advancing bounds
are ignored unless they contradict staged data; invalid calls fail the callback even when it returns
`LAMFLOW_OK`.

## Ports: names versus tags

Two independent identifiers, deliberately kept apart:

- A **name** belongs to the graph. It is what connects an edge, and exactly one node may produce it.
- A **tag** belongs to the kernel. It expresses what the port is *for* (`VIDEO`, `MASK`), so the
  kernel does not depend on YAML declaration order.

Port declarations take three forms — `"name"`, `"TAG:name"`, `"TAG:index:name"` — and the flat index
is simply declaration order.

```cpp
size_t i = cc.InputId("VIDEO", 0);     // by tag — recommended
size_t j = cc.InputIndex("frames");    // by edge name
// or a raw literal index, if you accept the coupling to declaration order
```

Both lookups return `LAMFLOW_INVALID_ID` when there is no match. Note that the flat index follows
**declaration order**, not tag-grouped order — so with a mix of tagged and untagged ports, index 0
really is the first one you wrote.

## Writing a kernel against raw `flow.h`

If you would rather not use `flow.hpp`, fill in a vtable directly:

```c
typedef struct {
  void* (*create)(void* factory);
  void (*get_contract)(void* factory, LamFlowContract* out);
  LamFlowStatus (*initialize)(void* self, LamFlowContext* ctx);
  LamFlowStatus (*begin_run)(void* self, LamFlowContext* ctx);
  LamFlowStatus (*process)(void* self, LamFlowContext* ctx);
  LamFlowStatus (*end_run)(void* self, LamFlowContext* ctx, uint32_t kind, const char* error);
  LamFlowStatus (*shutdown)(void* self, LamFlowContext* ctx);
  void (*destroy)(void* self);
} LamFlowKernelVTable;

LamFlowStatus lamflow_register_kernel(const char* name, const LamFlowKernelVTable* vt, void* factory);
```

Only `process` is required; the rest may be `NULL`. A stateless kernel must set `create` to
`NULL`. When `create` is present it must return a non-NULL instance pointer; returning `NULL`
reports a construction failure and is rejected before any lifecycle callback or `destroy`. The
engine copies `*vt` **by value** during the call, so `vt` may be a stack temporary — it does not need
static storage. The `factory` pointer, by contrast, is retained in the process-lifetime registry
(passed back to `create`/`get_contract` on every instantiation), so it must remain valid for the
process lifetime. No exception or panic may cross these callbacks.

Every `Context` and `Contract` method shown above has a plain C counterpart: `lamflow_ctx_input`,
`lamflow_ctx_emit`, `lamflow_ctx_option_i64`, `lamflow_contract_input_set_type`, and so on.

## Custom C++ types

`Packet::Make<T>` derives the type id from `typeid(T).name()` via FNV-1a, rather than from
`typeid(T).hash_code()` — `hash_code` is implementation-defined and is not guaranteed to agree
across shared libraries, which this project needs since C++ kernels and the Python bindings live in
different artifacts.

Mangled names still differ between compiler ABIs (GCC and Clang agree; MSVC does not). When kernels
built by different toolchains must interoperate, pin the identity explicitly:

```cpp
LAMFLOW_DECLARE_TYPE_NAME(MyDetection, "myproj.MyDetection");
```

Every custom type is registered as one complete descriptor: stable name, size, and alignment.
The size must be nonzero, the alignment must be a nonzero power of two, and the size must be a
multiple of the alignment, as required for a complete C/C++ object layout. The numeric id is not an
independent choice; it must equal `lamflow_type_id(stable_name)`.
`Packet::Make<T>`, `Contract::InputSet<T>`, and `Contract::OutputSet<T>` perform this registration
automatically. Plain C hosts register explicitly:

```c
const char* name = "myproj.MyDetection";
uint64_t id = lamflow_type_id(name);
LamFlowStatus status =
    lamflow_register_type_descriptor(id, name, sizeof(MyDetection), _Alignof(MyDetection));
```

Exact duplicate registration is idempotent. Reusing a stable name with another layout, or passing
an id that was not derived from that name, fails immediately. The former name-only
`lamflow_register_type_name` API was removed in ABI version 4 because it allowed contracts to appear
typed without declaring a cross-language layout.

The honest limitation: a custom type only travels within a same-language part of the graph. To cross
into Python or Rust, use `LAMFLOW_TYPE_BUFFER`, or `LAMFLOW_TYPE_STR` carrying JSON.

## Graph configuration

The topology, the threading and the flow-control policy are all configuration.

```yaml
executors:
  - name: cpu
    type: ThreadPoolExecutor
    num_threads: 4
    affinity: [2, 3]      # optional, Linux/Android, best effort
    priority: 10          # optional, SCHED_FIFO 1..99, needs privileges, best effort

nodes:
  - name: camera
    kernel: MySourceKernel
    executor: cpu         # a source (no inputs) must be on a pool, not a delegating executor
    output_ports: ["frames"]
    rate: 30              # Hz — delayed rescheduling, no worker sleep

  - name: detect
    kernel: MyDetectorKernel
    executor: cpu
    input_ports: ["VIDEO:frames"]
    output_ports: ["boxes"]
    max_in_flight: 2      # >1 needs an executor with more than one thread
    on_error: skip        # drop the bad frame instead of killing the graph
    input_queues: { packets: 2, overflow: drop_oldest }
    options:
      threshold: 0.5
      roi: { x: 8, y: 16 }

input_ports: []
output_ports: ["boxes"]
max_queue_size: 100
max_queued_packets: 500
watchdog_ms: 5000
stats: full
```

Node fields: `name`, `kernel` (or `type` for a subgraph instance), `input_ports`, `output_ports`,
`executor`, `max_in_flight`, `options`, `input_policy`, `input_queues`, `back_edges`, `on_error`,
`rate`.

`input_queues.packets` and `input_queues.overflow` (`block` by default) set the node-level defaults
for ordinary forward input ports. `ports` overrides either field independently by port name:

```yaml
input_queues:
  packets: 8
  overflow: block
  ports:
    video: { packets: 2, overflow: drop_oldest }
    latest_frame: { packets: 1, overflow: latest }
    metadata: { packets: 32 }
    control: { packets: 0 }
```

- `overflow: block` (default): lossless cooperative backpressure on internal producer-to-consumer
  edges (`packets > 0`), or unbounded (`packets: 0`). A full queue pauses the producer with its
  completed output retained without blocking the executor thread; dequeue resumes the pending flush.
  Direct graph-input edges cannot use bounded `block` (use graph-level `max_queued_packets` or a
  lossy overflow policy instead).
- `overflow: drop_oldest`: bounded (`packets >= 1`); evicts the oldest queued packet when full.
- `overflow: drop_newest`: bounded (`packets >= 1`); drops incoming packets when full while keeping
  older queued packets and advancing the input timestamp bound.
- `overflow: latest`: keeps only the single newest packet (requires explicit `packets: 1`).

Lossy drops are never silent: per-port counters and `lamflow_graph_dropped_count` record them, and
per-`(node, port, cause)` rate-limited WARN logs report them. Queue byte counters remain available
for diagnostics, but bytes do not participate in capacity enforcement.

Graph fields: `executors`, `nodes`, `subgraphs`, `include`, `input_ports`, `output_ports`,
`max_queue_size`, `max_queued_packets`, `watchdog_ms`, `stats`, `trace_capacity`.

### Input policies

| `type` | Behaviour |
|---|---|
| `sync` | default — fire when every input port has a packet, aligned by timestamp |
| `immediate` | each input port fires independently, waiting for no one |
| `sync_set` | grouped alignment: `sets` partitions the forward input ports only (back-edge ports are excluded and must not appear in a group); aligned within a group, independent across groups; use it only when groups must not wait for one another, since one set covering all forward ports is equivalent to default `sync` |
| `batch` | accumulate `capacity` timestamp-aligned packets and deliver them in one activation; multiple input ports are supported |

`input_policy` controls only how forward inputs trigger a kernel call; queue capacity and overflow
behaviour (`block`, `drop_oldest`, `drop_newest`, `latest`) live orthogonally under `input_queues`.

### Other node behaviour

- **`on_error`** — `abort` (default) fails the whole graph on any kernel failure. `skip` discards
  just that packet, advances the downstream timestamp bound, counts it in `errors` and logs a
  warning with exponential backoff. Use it for long-running pipelines where one bad frame should not
  be fatal. It applies to per-packet failures only: an `Initialize` or `BeginRun` failure is a
  fatal lifecycle problem. EndRun/Shutdown failures are cleanup failures and are reported separately.
- **`rate`** — source pacing in Hz. The engine guarantees at least `1/rate` seconds between
  `process` calls, and throttles before entering the kernel while holding no engine lock. Sources
  only; setting it on a non-source is a build-time error. Positive rates whose reciprocal periods
  exceed the supported duration range are rejected during configuration validation.
- **`back_edges`** — names an input port as a latest-value feedback register: capacity 1, keeps the
  newest value, consumed once, and excluded from readiness, termination and timestamp alignment.
  This is what allows a topology to contain a cycle; a cycle not broken by a back edge is still
  rejected at build time. Programmatic `GraphConfig` values passed to `GraphPlan::build` receive the same configuration validation as YAML entry points.
- **`subgraphs` / `type` / `include`** — define a reusable subgraph once and instantiate it with
  `type:`; it is inlined at graph-build time, so the runtime never sees a subgraph. Boundary input
  and output names must be disjoint. Instance nodes cannot set `executor`, `max_in_flight`,
  `options`, `input_policy`, `input_queues`, `back_edges`, `on_error`, `rate`, or `route`; configure
  those controls on the inner nodes instead.

Side packets carry constants that `options` cannot express — a loaded model, for instance. Set them
before `start`:

```c
LamFlowStatus lamflow_graph_set_side_packet(LamFlowGraph*, const char* name, LamFlowPacket pkt);
```

The call consumes `pkt` on every return path. Setting the same name again replaces the previous
value. The replaced packet is dropped after the internal side-packet and lifecycle locks are
released, so its external buffer release callback may safely re-enter `lamflow_graph_set_side_packet`.

## Observability

The engine cannot interrupt a stuck kernel, so it makes stuckness *visible*. If a kernel blocks on a
socket or a lock it occupies an executor thread; a few of those drain the pool and the graph goes
quiet. `wait_done_timeout` would only tell you "timed out" — not which node.

Source kernels should return quickly and call `cc.SourceYield(delay_ms)` when no input is currently
available. The engine then retries through the pool's delayed queue, leaving the worker free.
`rate:` uses the same mechanism. A source that blocks inside `Process` still occupies its worker.

```c
LamFlowNodeStats st = { .struct_size = sizeof(st) };
if (lamflow_graph_node_stats(graph, i, &st) && st.running && st.running_for_us > 5000000) {
  fprintf(stderr, "node %s has been running for %lld us\n", st.node_name,
          (long long)st.running_for_us);
}
```

| Field | Meaning |
|---|---|
| `struct_size` | **in**: you must set `sizeof(LamFlowNodeStats)` |
| `node_name`, `kernel_name` | lifetime follows the graph |
| `running`, `running_for_us` | currently inside a callback, and for how long |
| `processed`, `errors` | cumulative activation and failure counts |
| `total_process_us`, `max_process_us` | cumulative and worst-case callback duration |
| `packets_in`, `packets_out` | packets taken from inputs, packets dispatched downstream |
| `peak_queue_depth` | high-water mark observed when enqueuing downstream |
| `queued` | current backlog across all of this node's input edges |

`struct_size` is an **overflow guard**, not a compatibility shim: if it is smaller than the engine's
own `sizeof`, the call fails cleanly rather than writing past the end of your buffer. When statistics
are added, an old host recompiles and gets a clear error instead of memory corruption.

Lossless internal backpressure is observable per node input port:

```c
for (size_t p = 0; p < lamflow_graph_node_num_input_ports(graph, i); ++p) {
  LamFlowInputQueueStats q = { .struct_size = sizeof(q) };
  if (lamflow_graph_input_queue_stats(graph, i, p, &q) && q.blocked) {
    fprintf(stderr, "%s.%s blocked for %llu us (producer=%s)\n",
            q.node_name, q.port_name,
            (unsigned long long)q.blocked_for_us, q.producer_name);
  }
}
```

`queued_packets/bytes` are already in the consumer queue; `reserved_packets` are atomically
reserved by an upstream flush whose staging has not yet been dispatched. `peak_queued_*` are queue
high-water marks. `block_events` counts transitions into backpressure, while `total_blocked_us`
includes both completed waits and the currently active wait. `packet_capacity` is `0` when
unbounded; byte values are diagnostic only.

The engine also reports internal backpressure through the configured log callback. Events 1, 2,
4, 8, ... emit a warning with producer, consumer port, effective capacity, queued, reserved, and
incoming packet counts. When that warned event clears, an info message reports the blocked
duration. A terminal stall error includes the same queue-level context.

Rust hosts can additionally call `Input::backpressure_stats()` for global-watermark waits and
`Poller::backpressure_stats()` for bounded-Poller waits and drops. Both snapshots expose active
waiters, block events, current/cumulative blocked time, and the relevant capacity/queue context.
`graph.dump()` includes matching `watermark` and `poller` diagnostic lines. The same information is
reported through exponentially rate-limited WARN messages and matching recovery INFO messages.

No additional host-side query API is required for visualization. Use
`lamflow_graph_to_dot_view(g, LAMFLOW_DOT_COMPACT)` for a lower-noise live view, or
`LAMFLOW_DOT_DIAGNOSTICS` for full queue and backpressure detail. Diagnostics includes the global
watermark once in the graph title. Graph input
ports show only their own wait count/duration, avoiding the impression that the graph-wide limit is
per-port. Consumer edges show queue capacity/occupancy/reservations and block history; each Poller
is a cylinder with its policy, capacity, occupancy, drops, and block history. Active stalls are red
and thick; recovered stalls or drops remain amber so transient incidents stay visible. Multi-input
nodes contain a compact port summary. For sync-style policies, an empty open port that is preventing
an already-full sibling from draining is highlighted yellow as `WAITING`; immediate-policy inputs
are not inferred this way. Healthy edges retain only their port name. Durations automatically use
microseconds, milliseconds, or seconds; the title shows elapsed time since the current `start`.
A diagnostics legend explains red/yellow/amber states and dashed Poller subscriptions. SVG output
also carries hover tooltips with the full node, input-edge, and Poller snapshot. Every duration in
one statistics-enabled export is calculated from the same snapshot timestamp.

Both compact and diagnostics views label each node as `CREATED`, `IDLE`, `RUNNING`, `CLOSED`, or
`ERROR`. The border carries that state (green and thick for running, red and thick for error), while
the fill remains the latency heat map. Compact mode omits the per-port table, detailed edge
backpressure labels, Poller cylinders, and diagnostics legend.

The graph title also summarizes current hotspots: running nodes, error nodes, blocked producers,
likely waiting inputs, and dropped packets. Compact mode suppresses zero-valued packet/queue detail
for inactive nodes so large graphs remain scannable. Long visible labels are truncated with an
ellipsis, while SVG tooltips keep the complete node, kernel, namespace, executor, edge, and port
names. Nodes carry executor groups and stable state ordering; Graphviz rank/node spacing is tuned
without `concentrate`, so separate multi-port edges are never merged.
Compact and diagnostics executor legend boxes also show queued tasks, running/thread capacity,
peak queued tasks, and completed tasks.

Statistics-enabled views also show a sampling window. The first export covers the current run from
`start`; later exports use the interval since the previous export of the same view. Node labels keep
cumulative totals while adding interval packet deltas, rates, input/output deltas, and interval
latency. Diagnostic edges and Pollers add interval backpressure duration/event deltas and drops.
Port annotations name the likely bottleneck directly: a full consumer queue, a missing aligned
input, a slowly draining downstream consumer, the global packet limit, or a slow/dropping Poller.
Compact and diagnostics views keep independent baselines, and `reset` clears both.

Diagnostics also ranks the five most actionable nodes and input ports as `HOT #1` through
`HOT #5`. Active queue-full or aligned-input stalls seed an upstream traversal: the affected
producer chain is drawn in purple as `PRESSURE PATH`, while the direct cause keeps its stronger
red or yellow styling. This separates the place where pressure is observed from the upstream
operators whose output is currently unable to advance. See
`lamflow/examples/python/live_diagnostics/` for a host loop that writes periodic DOT snapshots and
renders SVG files when Graphviz is available.

```c
int64_t      lamflow_graph_counter_value(LamFlowGraph*, const char* name);
size_t       lamflow_graph_counter_count(LamFlowGraph*);
const char*  lamflow_graph_counter_name(LamFlowGraph*, size_t idx);
const char*  lamflow_graph_dump(LamFlowGraph*);
const char*  lamflow_graph_to_dot_view(LamFlowGraph*, LamFlowDotView view);
size_t       lamflow_graph_queue_depth(LamFlowGraph*, const char* port);
uint64_t     lamflow_graph_dropped_count(LamFlowGraph*, const char* port);
size_t       lamflow_graph_total_queued(LamFlowGraph*);
uint64_t     lamflow_graph_total_queued_bytes(LamFlowGraph*);
LamFlowGraphState lamflow_graph_state(LamFlowGraph*);
```

`lamflow_graph_to_dot_view(g, LAMFLOW_DOT_DIAGNOSTICS)` emits Graphviz DOT with a per-node latency
heat map — pipe it through `dot -Tsvg` to see where time goes. Nodes also show aggregate
queued/peak bytes, block event count, total blocked time, and the number of currently blocked input
ports. Counters set with
`Context::CounterAdd` are aggregated per graph and are far easier to assert on in a test than log
output.

`stats` selects runtime diagnostics: `basic` (default) keeps low-cost state, throughput, queue, and
backpressure counters; `full` additionally records callback timing, latency percentiles, CoW copies,
and executor timing; `off` keeps only state required for correct scheduling. Because both the
watchdog and the per-invocation trace depend on callback timing, setting `watchdog_ms > 0` or
`trace_capacity > 0` forces `full` and logs an INFO line naming which one did it. Legacy
`stats_timing: true/false` remains accepted as `full/basic`.

## Logging

```c
void lamflow_set_log_callback(void (*cb)(void* user, LamFlowLogLevel level, const char* msg),
                             void* user);
```

The engine is silent unless you install a sink — a library should not commandeer the host's stdout.
The callback may fire on any worker thread, so it must be thread-safe. The engine holds **no internal
lock** while calling it, which means locking or acquiring the GIL inside is safe and cannot form a
lock-order cycle with the engine. Do not call `lamflow_graph_*` from inside it.

Replacing or clearing the sink waits for dispatches that already started with the old `(cb, user)`
to finish. After `lamflow_set_log_callback` returns, the caller may reclaim the old `user` pointer.
If the setter is called from inside the callback itself, the current callback cannot be awaited; the
setter waits only for other threads, and the caller must keep `user` alive until the current callback
returns.

On a platform with a system logger, one line is enough:

```cpp
#include "lamflow/flow_platform_log.hpp"
lamflow::InstallPlatformLogSink();   // → logcat / os_log / HiLog
```

Link requirements: Android needs `-llog`, OpenHarmony needs `libhilog_ndk.z.so`, and on Apple
platforms `os_log` is already in libSystem.

## Threading and lifetime rules

The rules that actually bite, in one place:

1. **The engine holds no internal lock while a kernel runs.** Blocking, locking or taking the GIL
   inside `Initialize` / `BeginRun` / `Process` / `EndRun` / `Shutdown` is safe.
2. **`LamFlowContext*` and `LamFlowContract*` live only for their callback.** Storing either, or a
   packet borrowed from one, is a dangling reference.
3. **Observer and log callbacks run on the dispatching thread** — a pool thread if the producing node
   has an executor. Make them thread-safe, and do not re-enter `lamflow_graph_*` from them.
4. **Nodes without an `executor` run on the default executor**, an engine-owned thread pool sized to
   the CPU count (`default` is a reserved name; it is not configurable). So the default *is*
   concurrent and execution order is not deterministic. For deterministic, zero-concurrency
   execution, declare your own `DelegatingExecutor` and point the nodes at it (its tasks are pumped
   during blocking host calls).
5. **A source node (no input ports) cannot run on a delegating executor.** Its `process` typically
   blocks waiting for the next frame, which would monopolise the host thread and stall the graph.
   On a thread pool, use `SourceYield` or `rate` for cooperative waiting. Multiple cooperative
   sources may share one worker; a source that blocks in user code still consumes one.
6. **Graph input timestamps must strictly increase**, and `LAMFLOW_TS_UNSET` is not allowed there.
   Sentinels: `UNSET` < `UNSTARTED` < `PRE_STREAM` < `MIN` … `MAX` < `POST_STREAM` <
   `ONE_OVER_POST_STREAM` < `DONE`.

## OpenCV adapter

OpenCV integration is a separate optional adapter under `lamflow/adapters/opencv`; it is not part of
the core headers or the default installed SDK. Enable it explicitly when building/installing:

```bash
cmake -B build -DLAMFLOW_BUILD_OPENCV_ADAPTER=ON
cmake --build build
cmake --install build --prefix /opt/lamflow
```

Consumers request the component and link its interface target:

```cmake
find_package(lamflow REQUIRED COMPONENTS opencv)
target_link_libraries(my_cv_host PRIVATE lamflow::opencv)
```

```cpp
#include <lamflow/opencv.hpp>
```

```cpp
namespace lamflow {
int      CvDepth(int32_t dtype);
int32_t  DtypeFromCv(int cv_depth);
cv::Mat  CvWrap(const LamFlowBuffer& b);                 // zero-copy, no ownership
const cv::Mat CvView(const Packet& pkt);                // zero-copy; read-only by caller contract
LamFlowStatus  CvMutable(Packet& pkt, cv::Mat* out);     // writable; copies only if shared
Packet   NewMatPacket(int rows, int cols, int channels, int32_t dtype, cv::Mat* out);
Packet   PacketFromMat(const cv::Mat& m);               // copies m into a new packet
Packet   AdoptMat(cv::Mat&& m);                         // zero-copy, OpenCV-owned storage
}
```

`ndim == 2` is treated as single-channel `[H, W]`; `ndim == 3` as `[H, W, C]`. A returned `cv::Mat`
is valid only while the underlying `Packet` lives. `CvWrap` accepts only CPU layouts that
`cv::Mat` can represent without copying: pixels and channels must be contiguous, and the row
stride must be non-negative and at least the packed row size. Row padding is valid. Negative or
zero row strides on non-empty views, transposed/planar layouts, column padding, and unsupported
shapes or channel counts are rejected with `std::invalid_argument`. `PacketFromMat` accepts only
2-D Mats. `CvMutable` and `NewMatPacket` reject a null output pointer; `NewMatPacket` throws
`std::runtime_error` if engine allocation fails, before touching the output Mat.

`CvView` is a zero-copy view whose read-only behavior is a **caller contract**, not a type-system or
runtime guarantee. A `const cv::Mat` makes the Mat header const; it does not make the pixel storage
const, and `cv::Mat::data` remains `uchar*`. Never write through `CvView().data`, `const_cast`, or
another mutable alias. Such writes bypass Packet copy-on-write and can corrupt every packet sharing
the allocation. Use `CvMutable` for all writes; it copies first when the packet is shared.

Use `AdoptMat(std::move(mat))` when an existing OpenCV allocation should enter the graph without
copying. It retains a `cv::Mat` header, so normal Mats and non-contiguous ROIs remain alive through
OpenCV's reference count even when the original headers are released. The engine treats adopted
Mats as read-only; `CvMutable` copies before writing and therefore cannot corrupt another Mat alias.
Mats constructed around an unmanaged external pointer are rejected because a Mat header alone does
not describe how to release that allocation; use `PacketFromMat` or `Packet::AdoptBuffer` with an
explicit owner callback instead.

In-place processing follows the take-then-mutate rule:

```cpp
lamflow::Status Process(lamflow::Context& cc) override {
  lamflow::Packet p = cc.TakeInput(0);          // sole reference → mutation stays copy-free
  cv::Mat m;
  LAMFLOW_RET_CHECK(cc, lamflow::CvMutable(p, &m) == LAMFLOW_OK);
  cv::GaussianBlur(m, m, {5, 5}, 0);
  cc.Emit(0, std::move(p));
  return lamflow::Status::Ok();
}
```

Producing a new image is best done by letting the engine allocate:

```cpp
cv::Mat out;
lamflow::Packet p = lamflow::NewMatPacket(h, w, 3, LAMFLOW_DTYPE_U8, &out);
// ... fill `out` ...
cc.Emit(0, std::move(p).At(cc.InputTimestamp()));
```

## OpenCL and Vulkan shader caches

The optional GPU adapters keep compiled shader objects in process-lifetime caches so rebuilding a
graph reuses the same OpenCL kernels or Vulkan pipelines. There is no automatic entry bound or
eviction: a host that generates unbounded shader variants must clear the caches at a controlled
synchronization point.

~~~cpp
// OpenCL: lamflow/adapters/opencl/include/lamflow/opencl.hpp
auto stats = lamflow::ocl::Context::Shared()->kernel_cache_stats();
auto cleared = lamflow::ocl::Context::Shared()->ClearKernelCache();

// Vulkan: lamflow/adapters/vulkan/include/lamflow/vulkan.hpp
auto vk_stats = lamflow::vk::Context::Shared()->program_cache_stats();
auto vk_cleared = lamflow::vk::Context::Shared()->ClearProgramCache();
~~~

The statistics report entry counts and host-side cache-key bytes; they are not device-memory
estimates. A clear operation first excludes new adapter dispatches, then waits for the OpenCL queue
or Vulkan device to become idle, and only then destroys cached objects. If that wait fails, the cache
is left intact and the operation throws so the host can retry.

A successful clear invalidates every raw `cl_kernel` or `const Program&` previously returned by
`KernelFor` or `ProgramFor`. Adapter `Enqueue` calls are serialized with clear and may safely overlap
it. Direct cache users must finish using their handles before clear returns, and external users of the
underlying queue/device must provide their own synchronization. Do not invoke clear from a callback
that already holds the adapter dispatch mutex.

## The bundled C++ kernels

Available automatically when the bundled kernels component is linked. Most default registered
names carry the `Kernel` suffix; image I/O and optional FFmpeg audio/video kernels use the exact
names listed below.
DOT output displays the implementation language separately, so kernel names remain language-neutral.

`PassThroughKernel`, `ScaleKernel`, `SumKernel`, `SplitKernel`, `ZipKernel`, `FilterKernel`,
`SinkKernel`, `InvertKernel`, `MuxKernel`, `RangeSourceKernel`, `CastKernel`, `AffineKernel`,
`ClampKernel`, `ReduceKernel`, `AddScalarKernel`, `MultiplyScalarKernel`, `ImageRead`,
`ImageWrite`, `ImageEncode`, `ImageDecode`, `ResizeKernel`, `CropKernel`, `FlipKernel`,
`ImageSequenceRead`, `ImageSequenceWrite`, `ImageToAscii`.

`FeedbackAddKernel`, `BatchSumKernel`, and `StringifyKernel` are test/example kernels under
`lamflow/cpp/tests/kernels/`; they are deliberately not part of the default registry.
`NormalizeKernel` and the accidental `AbiProbeKernel` registration are not bundled.

`CastKernel`, `AffineKernel`, `ClampKernel`, `ReduceKernel`, and `InvertKernel` accept
zero-element CPU buffers whose data pointer is null. Non-empty CPU buffers still require a
non-null data pointer. Buffer-to-integer conversion maps NaN to zero, saturates infinities and
out-of-range finite values to the target endpoints, and rounds all other values to nearest
according to the current floating-point rounding mode.

`AddScalarKernel` and `MultiplyScalarKernel` can be used as ordinary Graph Nodes. For small dependent
operations, put the same Node descriptions inside an explicit `block`. Block is a native Rust-core
facility: it resolves each inner implementation through the ordinary language-neutral kernel registry,
so compatible Rust, C, and C++ kernels all use the same path. The outer Block is one runtime Node;
inner Packet values move directly between callbacks without Graph edge queues, backpressure, or
independent scheduling. The initial implementation accepts a linear, one-input/one-output chain:

```yaml
nodes:
  - name: preprocess
    input_ports: [in]
    output_ports: [prepared]
    block:
      - name: add
        kernel: AddScalarKernel
        input_ports: [in]
        output_ports: [tmp]
        options: {scalar: 2.0}
      - name: multiply
        kernel: MultiplyScalarKernel
        input_ports: [tmp]
        output_ports: [prepared]
        options: {scalar: 3.0}
```

`kernel` and `block` are mutually exclusive on the outer Node. Unknown or type-incompatible inner
kernels, nested Blocks, non-linear topology, and runtime scheduling controls on inner Nodes are
rejected explicitly. Block removes internal Graph scheduling boundaries; it does not promise loop
fusion, and each inner Kernel retains its normal contract and lifecycle callbacks.

They exist to demonstrate engine semantics — reading options, emitting in EndRun, timestamp
alignment, advancing bounds, `SourceDone` — and double as worked examples; see
[`lamflow/cpp/kernels/`](https://github.com/lamflow/lamflow/tree/main/lamflow/cpp/kernels). They are
present in the released SDK's `liblamflow.a`, but **not** in the crate published to crates.io, since
their sources live outside the crate directory.

### Image/CV kernels

The bundled image operators accept CPU, `U8`, two-dimensional grayscale or three-dimensional
HWC buffers. Strided and read-only inputs are packed when an operator needs contiguous pixels;
every transformed output is a newly allocated contiguous Rust Mat buffer. Transform nodes
preserve the input timestamp; source nodes receive an engine-assigned timestamp.

| Kernel | Input → output | Options |
| --- | --- | --- |
| `ImageRead` | source (`0` inputs + `path`) or `STRING` path → `BUFFER` | source mode requires `path`; `color_order: rgb|bgr` (default `rgb`) |
| `ImageWrite` | `BUFFER` → same `BUFFER` | required `path` ending in `.png`, `.jpg`, or `.jpeg`; `color_order`; `quality: 1..100` |
| `ImageEncode` | `BUFFER` → `BYTES` | required `format: png|jpg|jpeg`; `color_order`; `quality` |
| `ImageDecode` | `BYTES` → `BUFFER` | `color_order` |
| `ResizeKernel` | `BUFFER` → `BUFFER` | required positive `width`, `height`; `interpolation: nearest` |
| `CropKernel` | `BUFFER` → `BUFFER` | required positive `width`, `height`; `x`, `y` (default 0) |
| `FlipKernel` | `BUFFER` → `BUFFER` | `axis: horizontal|vertical` (default `horizontal`) |
| `ImageSequenceRead` | source → image `BUFFER` | required `pattern` with one `%d`/`%06d` placeholder; `start`, `step`, `count`, `color_order` |
| `ImageSequenceWrite` | image `BUFFER` → sink | required numbered `pattern`; `start`, `step`, `color_order`, `quality` |
| `ImageToAscii` | U8 grayscale/HWC `BUFFER` → `STRING` | `width` (default 80), `charset`, `invert` |

`color_order` describes the buffer channel order, not the encoded file order: PNG and JPEG files
are stored as RGB, and the codec swaps channels when BGR is requested. `ImageWrite` forwards
the original Packet after writing, preserving its metadata as well as its timestamp.
`ImageEncode` and `ImageDecode` perform the same codec work entirely in memory and do not
touch the filesystem. Geometry operators use nearest-neighbor sampling; the crop rectangle must
fit inside the source image.

`ImageSequenceRead` and `ImageSequenceWrite` use printf-style numbered paths such as
`frames/frame_%04d.png`. The reader stops at the first missing file when `count` is zero, or
fails when an explicit positive count requests a missing file. The writer creates parent
directories automatically. `ImageToAscii` is not image-specific: it accepts the same packed U8
grayscale or HWC layout from still images and decoded video frames, applies nearest-neighbor
sampling with terminal aspect correction, and emits one `STRING` packet per input frame.

`ImageRead` has two mutually exclusive modes. With `input_ports: []` and
`options.path`, it is a source that reads one image, emits it with an engine-assigned timestamp,
and calls `SourceDone()` so the graph can terminate normally. With one `STRING` input and no
`options.path`, it is a transform that reads the path carried by each input Packet. A source
without `options.path`, or a transform with `options.path`, fails during `Initialize()`.

```yaml
nodes:
  - name: read
    kernel: ImageRead
    input_ports: []
    output_ports: [image]
    options: {path: input.png}
input_ports: []
output_ports: [image]
```

`ImageRead` and `ImageWrite` are ordinary nodes, so they can be composed with geometry
operators inside a native Rust Block:

```yaml
nodes:
  - name: preprocess
    input_ports: [path]
    output_ports: [prepared]
    block:
      - name: read
        kernel: ImageRead
        input_ports: [path]
        output_ports: [image]
      - name: resize
        kernel: ResizeKernel
        input_ports: [image]
        output_ports: [resized]
        options: {width: 640, height: 480, interpolation: nearest}
      - name: flip
        kernel: FlipKernel
        input_ports: [resized]
        output_ports: [prepared]
        options: {axis: horizontal}
```

The codec backend is vendored `stb_image`/`stb_image_write`. It keeps bundled builds portable
without requiring system libpng or libjpeg packages; applications that need a faster or more
complete codec can replace the isolated implementation in `lamflow/cpp/kernels/cv/image_io.cc`.

### Optional FFmpeg audio/video kernels

These eleven C++ kernels require FFmpeg 5.1+ development files for CLI plugin builds, or FFmpeg 7.x
for Python runtime plugins. FFmpeg is an external system dependency and is not vendored. Build them
as separate audio/video plugins with `LAMFLOW_BUILD_FFMPEG_PLUGINS=ON`: `bin/lamflow` stays
FFmpeg-free and loads the CLI plugins from `bin/kernels/`, while Python loads its runtime-loader
plugins from the package `kernels/` directory. Native CLI plugins link directly to the build host's
FFmpeg shared libraries, so the target machine must provide the exact ABI majors listed in the
release archive's `FFMPEG-ABI.txt`; FFmpeg 5.1+ is only the build minimum. Python wheels use a
separate FFmpeg 7.x runtime loader and are not covered by that native manifest.

| Kernel | Input → output |
| --- | --- |
| `AudioCapture` | source → interleaved `F32` PCM `BUFFER` |
| `AudioFileRead` | source → encoded audio `BYTES` |
| `AudioFileWrite` | encoded audio `BYTES` → forwarded `BYTES` |
| `AudioDecode` | `format: mp3` or `format: wav` `BYTES` → interleaved `F32` PCM `BUFFER` |
| `AudioEncode` | PCM `BUFFER` → MP3 or WAV `BYTES` at stream close |
| `VideoCapture` | source → RGB24 `BUFFER` |
| `VideoFileRead` | source → encoded video `BYTES` |
| `VideoFileWrite` | encoded video `BYTES` → forwarded `BYTES` |
| `VideoDecode` | `format: h264` or `format: h265` `BYTES` → RGB24 `BUFFER` |
| `VideoEncode` | RGB24 `BUFFER` → H.264 or H.265 MP4 `BYTES` at stream close |
| `MediaMux` | video `BYTES` + audio `BYTES` → muxed MP4 `BYTES` at stream close |

`AudioEncode` concatenates PCM samples in arrival order and starts the output timeline at zero; input
timestamps, gaps, overlaps, and nonzero origins are not preserved. MP3 encoder delay/padding applies.
`VideoEncode` preserves input presentation timing: it normalizes the first frame to PTS zero and keeps
subsequent `timestamp_us` gaps, including variable-frame-rate cadence. Frame timestamps must be
non-negative and strictly increasing; duplicate or decreasing timestamps are rejected.
`video.fps_num` / `video.fps_den` remains stream rate metadata and supplies the nominal duration of the
final frame.

Both `AudioCapture` and `VideoCapture` also accept opt-in transient-error recovery options
`max_reconnects` (default `0`, disabled) and `reconnect_delay_ms` (default `100`). When enabled,
transient device read failures close and reopen the capture device, increment `audio.reconnects` /
`video.reconnects` counters, and preserve strictly monotonic output timestamps across reconnects.

See [`lamflow/examples/ffmpeg/`](https://github.com/lamflow/lamflow/tree/main/lamflow/examples/ffmpeg)
for graph examples, options, packet metadata, platform capture defaults, and the current
whole-stream memory and cooperative-cancellation limitations.
## Kernel plugins

Out-of-tree C/C++ shared libraries can be loaded by the `lamflow` CLI (from `kernels/` next to the
executable or via `LAMFLOW_KERNEL_PATH`) or directly in Python via `lamflow.load_plugin(path)`.
Plugins target the frozen **Plugin ABI v3** (`lamflow/plugin.h` / `lamflow/plugin.hpp`) and register
the exact same kernels and custom packet types as built-ins.

Starting in `v0.5.1`, installed SDKs export first-class CMake helpers so standalone plugin repos build
directly against a prebuilt release tarball without cloning the monorepo:

```cmake
find_package(lamflow REQUIRED)
lamflow_add_plugin(my_plugin SOURCES my_kernel.cc)
# Also exported: lamflow::plugin (interface target) and lamflow::cli (imported CLI executable)
```

Once built, inspect your plugin's machine-readable port contracts and profile graphs directly from the CLI:

```bash
LAMFLOW_KERNEL_PATH=./build lamflow kernels --json --contracts
LAMFLOW_KERNEL_PATH=./build lamflow run pipeline.yaml --json --trace trace.json --diag-dot diag.dot
```

- **5-minute template:** [`lamflow/lamflow-plugin-template`](https://github.com/lamflow/lamflow-plugin-template)
- **Flagship ONNX Runtime plugin & benchmark:** [`lamflow/lamflow-onnx`](https://github.com/lamflow/lamflow-onnx)
- **Reference:** [Kernel plugin guide](https://github.com/lamflow/lamflow/blob/main/docs/kernel-plugins.md) (discovery rules, ABI v3 stability commitment, linking, and security)

## Mobile embedding

First-class packaged SDKs:

- **Android Prefab AAR + Kotlin SDK** ([`lamflow/android`](https://github.com/lamflow/lamflow/tree/main/lamflow/android)) — 1-line Gradle dependency (`io.github.lamflow:lamflow-android`) exposing `dev.lamflow.*` Kotlin bindings plus STL-agnostic (`stl: "none"`) Prefab C/C++ target `lamflow-android::lamflow` (16 KB page-aligned for Android 15+).
- **Apple `CLamFlow.xcframework` + SwiftPM** ([`lamflow/apple`](https://github.com/lamflow/lamflow/tree/main/lamflow/apple)) — single XCFramework covering `ios-arm64`, `ios-arm64-simulator`, and `macos-arm64` with `import LamFlow` Swift wrapper and C/C++ headers (`<CLamFlow/flow.h>`, `<CLamFlow/flow.hpp>`).

Static-link examples:

- [Android CameraX Real-Time Vision (JNI + Prebuilt SDK)](https://github.com/lamflow/lamflow/tree/main/lamflow/examples/android/camerax_vision)
- [Android Minimal Hello World (JNI)](https://github.com/lamflow/lamflow/tree/main/lamflow/examples/android/hello_world)
- [iOS (Swift)](https://github.com/lamflow/lamflow/tree/main/lamflow/examples/ios/hello_world)
- [HarmonyOS (NAPI)](https://github.com/lamflow/lamflow/tree/main/lamflow/examples/harmonyos/hello_world)

Call `lamflow::InstallPlatformLogSink()` early so engine diagnostics land in the platform log.

## Where next

- [Rust API reference](../rust/) — for a Rust host or Rust kernels
- [Python API reference](../python/) — for the `lamflow` Python package
- [Design document](../design/) — scheduling model, timestamp and termination semantics, lock
  ordering rules, and the decision log (Chinese)
- [Runnable C++ examples](https://github.com/lamflow/lamflow/tree/main/lamflow/examples/cpp) —
  `hello_world` (external host against `flow.h`) and `custom_type` (a custom C++ payload)
