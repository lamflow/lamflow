//! 跨界结构体的布局一致性测试。
//!
//! 与 `cpp/abi_assert.cc` 的 `static_assert` **钉在同一组常量上**:任一侧改了字段
//! 而忘了同步另一侧,构建/测试就会失败,而不是留到运行期内存错乱。
//!
//! 这些数字不是"从代码里读出来的",而是**契约**。改它们必须同时改:
//!   1. `include/flow.h` 的结构体定义
//!   2. `cpp/abi_assert.cc` 的 static_assert
//!   3. 本文件
//!   4. 提升 `LAMFLOW_ABI_VERSION`

use std::mem::{align_of, offset_of, size_of};

use lamflow::ffi::{
    LamFlowBuffer, LamFlowInputQueueStats, LamFlowKernelRegistration, LamFlowNodeStats,
    LamFlowPacket, LamFlowTypeRegistration,
};

#[test]
fn lamflow_packet_layout() {
    assert_eq!(size_of::<LamFlowPacket>(), 40, "LamFlowPacket size");
    assert_eq!(align_of::<LamFlowPacket>(), 8, "LamFlowPacket alignment");
    assert_eq!(offset_of!(LamFlowPacket, payload), 0);
    assert_eq!(offset_of!(LamFlowPacket, type_id), 8);
    assert_eq!(offset_of!(LamFlowPacket, timestamp), 16);
    assert_eq!(offset_of!(LamFlowPacket, owner), 24);
    assert_eq!(offset_of!(LamFlowPacket, drop_fn), 32);
}

#[test]
fn plugin_batch_registration_layout() {
    assert_eq!(size_of::<LamFlowKernelRegistration>(), 32);
    assert_eq!(align_of::<LamFlowKernelRegistration>(), 8);
    assert_eq!(offset_of!(LamFlowKernelRegistration, name), 0);
    assert_eq!(offset_of!(LamFlowKernelRegistration, vtable), 8);
    assert_eq!(offset_of!(LamFlowKernelRegistration, factory), 16);
    assert_eq!(offset_of!(LamFlowKernelRegistration, language), 24);

    assert_eq!(size_of::<LamFlowTypeRegistration>(), 32);
    assert_eq!(align_of::<LamFlowTypeRegistration>(), 8);
    assert_eq!(offset_of!(LamFlowTypeRegistration, type_id), 0);
    assert_eq!(offset_of!(LamFlowTypeRegistration, name), 8);
    assert_eq!(offset_of!(LamFlowTypeRegistration, size), 16);
    assert_eq!(offset_of!(LamFlowTypeRegistration, align), 24);
}

#[test]
fn flow_buffer_layout() {
    // data(8) + shape[8](64) + strides[8](64) + ndim(4) + dtype(4) + flags(4) + device(4) + reserved[2](16)
    assert_eq!(size_of::<LamFlowBuffer>(), 168, "LamFlowBuffer size");
    assert_eq!(align_of::<LamFlowBuffer>(), 8, "LamFlowBuffer alignment");
    assert_eq!(offset_of!(LamFlowBuffer, data), 0);
    assert_eq!(offset_of!(LamFlowBuffer, shape), 8);
    assert_eq!(offset_of!(LamFlowBuffer, strides), 72);
    assert_eq!(offset_of!(LamFlowBuffer, ndim), 136);
    assert_eq!(offset_of!(LamFlowBuffer, dtype), 140);
    assert_eq!(offset_of!(LamFlowBuffer, flags), 144);
    assert_eq!(offset_of!(LamFlowBuffer, device), 148);
    assert_eq!(offset_of!(LamFlowBuffer, reserved), 152);
}

#[test]
fn flow_node_stats_uses_struct_size_for_forward_compat() {
    // 与 LamFlowBuffer 不同,统计结构体用入参 struct_size 做前向兼容(见 docs/design.md §15.1),
    // 所以这里只钉住「struct_size 是第一个字段」这一契约,而不钉总大小。
    assert_eq!(offset_of!(LamFlowNodeStats, struct_size), 0);
    assert_eq!(size_of::<u32>(), 4);
}

#[test]
fn input_queue_stats_uses_struct_size_for_forward_compat() {
    assert_eq!(offset_of!(LamFlowInputQueueStats, struct_size), 0);
    assert_eq!(size_of::<u32>(), 4);
}

#[test]
fn abi_version_matches_header() {
    // include/flow.h: #define LAMFLOW_ABI_VERSION 6u
    assert_eq!(lamflow::ffi::lamflow_abi_version(), 6);
}

#[test]
fn invalid_id_matches_header() {
    // include/flow.h: #define LAMFLOW_INVALID_ID ((size_t)-1)
    assert_eq!(lamflow::ffi::INVALID_ID, usize::MAX);
}

#[test]
fn status_codes_match_header() {
    use lamflow::status::code;
    assert_eq!(code::OK, 0);
    assert_eq!(code::INVALID_ARG, 1);
    assert_eq!(code::NOT_FOUND, 2);
    assert_eq!(code::KERNEL, 3);
    assert_eq!(code::PANIC, 4);
    assert_eq!(code::WOULD_BLOCK, 5);
    assert_eq!(code::TIMEOUT, 6);
    assert_eq!(code::CANCELLED, 7);
    assert_eq!(code::CLOSED, 8);
    assert_eq!(code::ABI, 9);
    assert_eq!(code::UNSUPPORTED, 10);
    assert_eq!(code::STATE, 11);
}

#[test]
fn poller_overflow_policy_ids_match_header() {
    use lamflow::ffi::{
        LAMFLOW_POLLER_BLOCK, LAMFLOW_POLLER_DROP_NEWEST, LAMFLOW_POLLER_DROP_OLDEST,
        LAMFLOW_POLLER_LATEST,
    };
    assert_eq!(LAMFLOW_POLLER_BLOCK, 0);
    assert_eq!(LAMFLOW_POLLER_DROP_OLDEST, 1);
    assert_eq!(LAMFLOW_POLLER_DROP_NEWEST, 2);
    assert_eq!(LAMFLOW_POLLER_LATEST, 3);
}

#[test]
fn dot_view_ids_match_header() {
    use lamflow::ffi::{LAMFLOW_DOT_COMPACT, LAMFLOW_DOT_DIAGNOSTICS, LAMFLOW_DOT_TOPOLOGY};
    assert_eq!(LAMFLOW_DOT_TOPOLOGY, 0);
    assert_eq!(LAMFLOW_DOT_COMPACT, 1);
    assert_eq!(LAMFLOW_DOT_DIAGNOSTICS, 2);
}

#[test]
fn builtin_type_ids_match_header() {
    use lamflow::packet::type_id;
    assert_eq!(type_id::NONE, 0);
    assert_eq!(type_id::BYTES, 1);
    assert_eq!(type_id::I64, 2);
    assert_eq!(type_id::F64, 3);
    assert_eq!(type_id::BOOL, 4);
    assert_eq!(type_id::STR, 5);
    assert_eq!(type_id::BUFFER, 6);
    assert_eq!(type_id::HOST_OBJECT, 7);
}

/// `type_id` 的哈希算法:C++ 与 Rust **各有一份独立手写实现**,必须同结果。
///
/// ADR #22:`type_id` = FNV-1a(修饰名),0..15 让给内建类型。C++ 在 `flow.hpp` 的
/// `Fnv1a` + `NormalizeTypeId`,Rust 在 `packet::fnv1a_type_id`。任何一侧动了 offset
/// basis、乘子、或那个 `< 16` 的规避分支,跨语言类型校验就会**静默失配** —— 同一个类型
/// 在两边算出不同 id,契约检查形同虚设,而且不会有任何报错。
///
/// 故把同一个字面量在两侧钉死:这里运行期断言,`cpp/abi_assert.cc` 编译期 `static_assert`,
/// 取的是同一个数。期望值由第三方实现(Python)独立算出,不是从任一侧抄来的。
#[test]
fn type_id_hash_matches_cpp_side() {
    use lamflow::packet::fnv1a_type_id;

    // 与 cpp/abi_assert.cc 的 static_assert 同一个常量。
    assert_eq!(
        fnv1a_type_id("lamflow.test.Stable"),
        0x46C4_802D_7FF5_1D1A,
        "Rust 侧 FNV-1a 与 C++ 侧不再一致 —— 跨语言 type_id 会静默失配"
    );

    // 修饰名示例:Itanium ABI 下 `int` 的 typeid().name() 是 "i"、`double` 是 "d"。
    // 这两条钉的是「同一个字符串两侧必得同一个数」,故值同样由 Python 独立算出。
    assert_eq!(fnv1a_type_id("i"), 0xAF63_E44C_8601_FA24);
    assert_eq!(fnv1a_type_id("d"), 0xAF63_D94C_8601_E773);

    // 内建区(0..15)必须被规避:自定义标识永不落进去。
    // 直接构造小哈希不可行(64 位 FNV 撞进 0..15 的概率约 1e-18),故改为
    // 大量取样都 >= 16 —— 配合 C++ 侧对 NormalizeTypeId(0/15/16/17) 的编译期断言,
    // 两处合起来覆盖了这条规则的边界与实效。
    for i in 0..2000 {
        assert!(
            fnv1a_type_id(&format!("lamflow.sample.{i}")) >= 16,
            "自定义 type_id 不得落入内建区 0..15"
        );
    }
}

#[test]
fn c_type_id_entry_point_matches_rust_hash() {
    use std::ffi::CString;

    let name = CString::new("lamflow.test.Stable").unwrap();
    let id = unsafe { lamflow::ffi::lamflow_type_id(name.as_ptr()) };
    assert_eq!(id, lamflow::packet::fnv1a_type_id("lamflow.test.Stable"));
}

#[test]
fn dtype_ids_and_sizes_match_header() {
    use lamflow::packet::{dtype, dtype_size};
    assert_eq!(dtype::U8, 0);
    assert_eq!(dtype::I8, 1);
    assert_eq!(dtype::U16, 2);
    assert_eq!(dtype::I16, 3);
    assert_eq!(dtype::I32, 4);
    assert_eq!(dtype::I64, 5);
    assert_eq!(dtype::F16, 6);
    assert_eq!(dtype::F32, 7);
    assert_eq!(dtype::F64, 8);
    assert_eq!(dtype_size(dtype::F32), 4);
}

#[test]
fn timestamp_sentinels_match_header() {
    use lamflow::Timestamp;
    assert_eq!(Timestamp::unset().0, i64::MIN);
    assert_eq!(Timestamp::unstarted().0, i64::MIN + 1);
    assert_eq!(Timestamp::pre_stream().0, i64::MIN + 2);
    assert_eq!(Timestamp::min().0, i64::MIN + 3);
    assert_eq!(Timestamp::max().0, i64::MAX - 3);
    assert_eq!(Timestamp::post_stream().0, i64::MAX - 2);
    assert_eq!(Timestamp::one_over_post_stream().0, i64::MAX - 1);
    assert_eq!(Timestamp::done().0, i64::MAX);
}

#[test]
fn max_dims_matches_header() {
    // include/flow.h: #define LAMFLOW_MAX_DIMS 8 —— 改它会改变 LamFlowBuffer 布局
    assert_eq!(lamflow::packet::MAX_DIMS, 8);
}

#[test]
fn kernel_hooks_layout_matches_c_header() {
    use lamflow::ffi::{
        LamFlowKernelHooks, LamFlowKernelHooksRegistration, LamFlowKernelVTable,
        LAMFLOW_OPTIONS_MERGE_PATCH, LAMFLOW_OPTIONS_REPLACE,
    };
    assert_eq!(
        size_of::<LamFlowKernelVTable>(),
        8 * size_of::<Option<extern "C" fn()>>()
    );
    assert_eq!(offset_of!(LamFlowKernelHooks, struct_size), 0);
    assert_eq!(
        offset_of!(LamFlowKernelHooks, on_options_updated),
        size_of::<usize>()
    );
    assert_eq!(size_of::<LamFlowKernelHooks>(), 2 * size_of::<usize>());
    assert_eq!(offset_of!(LamFlowKernelHooksRegistration, name), 0);
    assert_eq!(
        offset_of!(LamFlowKernelHooksRegistration, hooks),
        size_of::<usize>()
    );
    assert_eq!(
        size_of::<LamFlowKernelHooksRegistration>(),
        2 * size_of::<usize>()
    );
    assert_eq!(LAMFLOW_OPTIONS_MERGE_PATCH, 0);
    assert_eq!(LAMFLOW_OPTIONS_REPLACE, 1);
}
