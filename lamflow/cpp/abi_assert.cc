/*
 * abi_assert.cc —— 跨界结构体布局的编译期校验(C++ 侧)。
 *
 * 本文件不含任何运行时逻辑。它把 flow.h 里跨 FFI 结构体的 sizeof/offsetof
 * 钉在一组显式常量上;Rust 侧 tests/abi_layout.rs 钉的是同一组常量。
 * 任何一侧改了字段而忘了同步另一侧,构建就会失败 —— 而不是留到运行期内存错乱。
 *
 * 顺带保持 flow.hpp 的 LAMFLOW_REGISTER_KERNEL 宏处于「被编译」状态(编译期覆盖)。
 */
#include <cstddef>
#include <cstdint>

#include "lamflow/flow.hpp"
#include "lamflow/gpu_buffer.hpp"
#include "lamflow/plugin.h"

/* 只在 64 位平台断言具体数值;其它平台仅校验相对关系 */
#if UINTPTR_MAX == 0xFFFFFFFFFFFFFFFFu

static_assert(sizeof(void*) == 8, "expected 64-bit pointer");

/* LamFlowPacket: payload | type_id | timestamp | owner | drop_fn */
static_assert(sizeof(LamFlowPacket) == 40, "LamFlowPacket size changed — sync tests/abi_layout.rs");
static_assert(alignof(LamFlowPacket) == 8, "LamFlowPacket alignment changed");
static_assert(offsetof(LamFlowPacket, payload) == 0, "LamFlowPacket::payload offset changed");
static_assert(offsetof(LamFlowPacket, type_id) == 8, "LamFlowPacket::type_id offset changed");
static_assert(offsetof(LamFlowPacket, timestamp) == 16, "LamFlowPacket::timestamp offset changed");
static_assert(offsetof(LamFlowPacket, owner) == 24, "LamFlowPacket::owner offset changed");
static_assert(offsetof(LamFlowPacket, drop_fn) == 32, "LamFlowPacket::drop_fn offset changed");

/* LamFlowKernelVTable: 8 个函数指针 */
static_assert(sizeof(LamFlowKernelVTable) == 64, "LamFlowKernelVTable size changed");
static_assert(alignof(LamFlowKernelVTable) == 8, "LamFlowKernelVTable alignment changed");
static_assert(offsetof(LamFlowKernelVTable, create) == 0, "vtable::create offset changed");
static_assert(offsetof(LamFlowKernelVTable, get_contract) == 8, "vtable::get_contract offset changed");
static_assert(offsetof(LamFlowKernelVTable, initialize) == 16, "vtable::initialize offset changed");
static_assert(offsetof(LamFlowKernelVTable, begin_run) == 24, "vtable::begin_run offset changed");
static_assert(offsetof(LamFlowKernelVTable, process) == 32, "vtable::process offset changed");
static_assert(offsetof(LamFlowKernelVTable, end_run) == 40, "vtable::end_run offset changed");
static_assert(offsetof(LamFlowKernelVTable, shutdown) == 48, "vtable::shutdown offset changed");
static_assert(offsetof(LamFlowKernelVTable, destroy) == 56, "vtable::destroy offset changed");

/* Plugin batch registration entries are additive C ABI structs. */
static_assert(sizeof(LamFlowKernelRegistration) == 32, "LamFlowKernelRegistration size changed");
static_assert(alignof(LamFlowKernelRegistration) == 8, "LamFlowKernelRegistration alignment changed");
static_assert(offsetof(LamFlowKernelRegistration, name) == 0, "kernel registration name offset changed");
static_assert(offsetof(LamFlowKernelRegistration, vtable) == 8, "kernel registration vtable offset changed");
static_assert(offsetof(LamFlowKernelRegistration, factory) == 16, "kernel registration factory offset changed");
static_assert(offsetof(LamFlowKernelRegistration, language) == 24, "kernel registration language offset changed");

static_assert(sizeof(LamFlowTypeRegistration) == 32, "LamFlowTypeRegistration size changed");
static_assert(alignof(LamFlowTypeRegistration) == 8, "LamFlowTypeRegistration alignment changed");
static_assert(offsetof(LamFlowTypeRegistration, type_id) == 0, "type registration id offset changed");
static_assert(offsetof(LamFlowTypeRegistration, name) == 8, "type registration name offset changed");
static_assert(offsetof(LamFlowTypeRegistration, size) == 16, "type registration size offset changed");
static_assert(offsetof(LamFlowTypeRegistration, align) == 24, "type registration align offset changed");

/* Additive Core ABI v6 / Plugin ABI v3 runtime control-plane structs (v0.8.x). */
static_assert(sizeof(LamFlowKernelHooks) == 16, "LamFlowKernelHooks size changed — sync tests/abi_layout.rs");
static_assert(alignof(LamFlowKernelHooks) == 8, "LamFlowKernelHooks alignment changed");
static_assert(offsetof(LamFlowKernelHooks, struct_size) == 0, "hooks::struct_size offset changed");
static_assert(offsetof(LamFlowKernelHooks, on_options_updated) == 8, "hooks::on_options_updated offset changed");

static_assert(sizeof(LamFlowKernelHooksRegistration) == 16, "LamFlowKernelHooksRegistration size changed");
static_assert(alignof(LamFlowKernelHooksRegistration) == 8, "LamFlowKernelHooksRegistration alignment changed");
static_assert(offsetof(LamFlowKernelHooksRegistration, name) == 0, "hooks registration name offset changed");
static_assert(offsetof(LamFlowKernelHooksRegistration, hooks) == 8, "hooks registration hooks offset changed");

static_assert(LAMFLOW_KERNEL_PLUGIN_API_V3_BASE_SIZE == 40,
              "Plugin ABI v3 base size must remain 40 bytes on 64-bit for v0.5-v0.7 plugins");
static_assert(sizeof(LamFlowKernelPluginApi) == 48,
              "LamFlowKernelPluginApi size changed — sync cli/src/plugin.rs and tests/c_abi_v6.rs");
static_assert(offsetof(LamFlowKernelPluginApi, register_kernel_hooks) == 40,
              "LamFlowKernelPluginApi::register_kernel_hooks must be strictly appended at offset 40");

/* LamFlowBuffer: data | shape[8] | strides[8] | ndim | dtype | flags | device | reserved[2] */
static_assert(sizeof(LamFlowBuffer) == 8 + 64 + 64 + 4 + 4 + 4 + 4 + 16,
              "LamFlowBuffer size changed — sync Rust side and bump LAMFLOW_ABI_VERSION");
static_assert(alignof(LamFlowBuffer) == 8, "LamFlowBuffer alignment changed");
static_assert(offsetof(LamFlowBuffer, data) == 0, "LamFlowBuffer::data offset changed");
static_assert(offsetof(LamFlowBuffer, shape) == 8, "LamFlowBuffer::shape offset changed");
static_assert(offsetof(LamFlowBuffer, strides) == 72, "LamFlowBuffer::strides offset changed");
static_assert(offsetof(LamFlowBuffer, ndim) == 136, "LamFlowBuffer::ndim offset changed");
static_assert(offsetof(LamFlowBuffer, dtype) == 140, "LamFlowBuffer::dtype offset changed");
static_assert(offsetof(LamFlowBuffer, flags) == 144, "LamFlowBuffer::flags offset changed");
static_assert(offsetof(LamFlowBuffer, device) == 148, "LamFlowBuffer::device offset changed");
static_assert(offsetof(LamFlowBuffer, reserved) == 152, "LamFlowBuffer::reserved offset changed");
static_assert(LAMFLOW_MAX_DIMS == 8, "changing LAMFLOW_MAX_DIMS alters LamFlowBuffer layout");

static_assert(offsetof(LamFlowInputQueueStats, struct_size) == 0,
              "LamFlowInputQueueStats::struct_size must remain first");
#endif /* 64-bit */

/* 状态码 / 时间戳哨兵的取值约定 */
static_assert(LAMFLOW_OK == 0, "LAMFLOW_OK must be 0");
static_assert(LAMFLOW_DOT_TOPOLOGY == 0, "LAMFLOW_DOT_TOPOLOGY must be 0");
static_assert(LAMFLOW_DOT_COMPACT == 1, "LAMFLOW_DOT_COMPACT must be 1");
static_assert(LAMFLOW_DOT_DIAGNOSTICS == 2, "LAMFLOW_DOT_DIAGNOSTICS must be 2");
static_assert(LAMFLOW_TS_UNSET < LAMFLOW_TS_UNSTARTED, "timestamp sentinel ordering is wrong");
static_assert(LAMFLOW_TS_UNSTARTED < LAMFLOW_TS_PRE_STREAM, "timestamp sentinel ordering is wrong");
static_assert(LAMFLOW_TS_PRE_STREAM < LAMFLOW_TS_MIN, "timestamp sentinel ordering is wrong");
static_assert(LAMFLOW_TS_MIN < LAMFLOW_TS_MAX, "timestamp sentinel ordering is wrong");
static_assert(LAMFLOW_TS_MAX < LAMFLOW_TS_POST_STREAM, "timestamp sentinel ordering is wrong");
static_assert(LAMFLOW_TS_POST_STREAM < LAMFLOW_TS_ONE_OVER_POST_STREAM, "timestamp sentinel ordering is wrong");
static_assert(LAMFLOW_TS_ONE_OVER_POST_STREAM < LAMFLOW_TS_DONE, "timestamp sentinel ordering is wrong");
static_assert(LAMFLOW_ABI_VERSION == 6, "C ABI version must track the v6 lifecycle interface");
static_assert(LAMFLOW_OPTIONS_MERGE_PATCH == 0u, "LAMFLOW_OPTIONS_MERGE_PATCH must be 0");
static_assert(LAMFLOW_OPTIONS_REPLACE == 1u, "LAMFLOW_OPTIONS_REPLACE must be 1");

/* ---- type_id 的哈希算法:C++ 与 Rust 各有一份独立实现,必须同结果 ----
 *
 * ADR #22:`type_id` = FNV-1a(修饰名),并把 0..15 让给内建类型。C++ 侧在
 * `flow.hpp` 的 `Fnv1a` + `NormalizeTypeId`,Rust 侧在 `packet.rs` 的
 * `fnv1a_type_id` —— **两份各自手写的实现**。任何一侧动了常量、乘子或
 * 那个 `< 16` 的规避分支,跨语言的类型校验就会静默失配(同一个类型在两边
 * 算出不同 id,契约检查形同虚设)。
 *
 * 故把同一个字面量在**两侧**钉死:这里编译期 `static_assert`,Rust 侧
 * `tests/abi_layout.rs` 运行期 `assert_eq!`,取的是同一个数。
 * 期望值由第三方实现(Python)独立算出,不是从任一侧抄来的。 */
static_assert(lamflow::Fnv1a("") == 14695981039346656037ULL,
              "FNV-1a 64 位 offset basis 变了 —— 与 Rust 侧 fnv1a_type_id 不再一致");
static_assert(lamflow::NormalizeTypeId(lamflow::Fnv1a("lamflow.test.Stable")) ==
                  0x46C4802D7FF51D1AULL,
              "type_id 哈希结果变了 —— 必须与 tests/abi_layout.rs 的同名常量同步");

/* 内建区规避:0..15 留给内建类型,自定义标识不得落进去。 */
static_assert(lamflow::NormalizeTypeId(0) == 16, "NormalizeTypeId must lift 0 out of the builtin range");
static_assert(lamflow::NormalizeTypeId(15) == 31, "NormalizeTypeId must lift 15 out of the builtin range");
static_assert(lamflow::NormalizeTypeId(16) == 16, "NormalizeTypeId must leave 16 alone");
static_assert(lamflow::NormalizeTypeId(17) == 17, "NormalizeTypeId must leave 17 alone");

/* LamFlowGpuBuffer ("lamflow.gpu.Buffer") cross-plugin ABI v1 invariants. */
static_assert(LAMFLOW_GPU_BUFFER_ABI_VERSION == 1, "LamFlowGpuBuffer ABI version changed");
static_assert(offsetof(LamFlowGpuBuffer, struct_size) == 0,
              "LamFlowGpuBuffer::struct_size must remain at offset 0");
static_assert(offsetof(LamFlowGpuBuffer, version) == 4,
              "LamFlowGpuBuffer::version must remain at offset 4");
static_assert(lamflow::NormalizeTypeId(lamflow::Fnv1a(LAMFLOW_GPU_BUFFER_TYPE_NAME)) >= 16,
              "LamFlowGpuBuffer type id must avoid builtin range");

/* ---- 保持糖层宏路径处于编译状态(不参与运行,仅编译期覆盖)---- */
namespace {
class AbiProbeKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) { c.InputSetAny(0); }
  lamflow::Status Process(lamflow::Context&) override { return lamflow::Status::Ok(); }
};
}  // namespace

LAMFLOW_REGISTER_KERNEL(AbiProbeKernel)
