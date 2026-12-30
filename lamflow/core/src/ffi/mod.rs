//! The C ABI layer: the implementation behind `include/lamflow/flow.h`.
//!
//! Conventions:
//!  * Every exported function is wrapped in `catch_unwind` — letting a Rust panic cross an FFI
//!    boundary is undefined behaviour.
//!  * On failure the thread-local `lamflow_last_error` is set, so the caller can obtain a readable
//!    reason.
//!  * Structs that cross the boundary are `#[repr(C)]`, with the layout pinned from both sides by
//!    `tests/abi_layout.rs` and `cpp/abi_assert.cc`.
//!  * Every exported function null-checks its pointers and returns an error code or a default
//!    value rather than crashing.
//!
//! On `missing_safety_doc`: the functions here are consumed by **C callers**, whose safety
//! contract — pointer validity, ownership transfer, lifetimes — is authoritatively defined by the
//! comments in `include/lamflow/flow.h`, which is the documentation C and C++ users actually read.
//! Restating it here in Rust `# Safety` form would only create two descriptions that drift apart,
//! so the lint is waived for the whole module.
#![allow(clippy::missing_safety_doc)]

use std::ffi::{c_char, CStr};
use std::panic::{catch_unwind, AssertUnwindSafe};

use crate::context::Context;
use crate::graph::Input;
use crate::kernel::Contract;
use crate::kernel_runner::KernelRunner;
use crate::runtime::last_error;
use crate::status::{code, Error};

/// Public C ABI version for the explicit instance/run kernel lifecycle.
///
/// Version 6 makes a present `create` callback returning NULL a construction failure;
/// stateless kernels must set `create` to NULL.
pub const ABI_VERSION: u32 = 6;

pub const TERMINATION_NORMAL: u32 = 0;
pub const TERMINATION_ERROR: u32 = 1;
pub const TERMINATION_CANCELLED: u32 = 2;

pub const INVALID_ID: usize = usize::MAX;
pub const LAMFLOW_POLLER_BLOCK: i32 = 0;
pub const LAMFLOW_POLLER_DROP_OLDEST: i32 = 1;
pub const LAMFLOW_POLLER_DROP_NEWEST: i32 = 2;
pub const LAMFLOW_POLLER_LATEST: i32 = 3;
pub const LAMFLOW_OPTIONS_MERGE_PATCH: u32 = 0;
pub const LAMFLOW_OPTIONS_REPLACE: u32 = 1;

// ---------------------------------------------------------------- 工具

fn guard<F: FnOnce() -> i32>(f: F) -> i32 {
    match catch_unwind(AssertUnwindSafe(f)) {
        Ok(v) => v,
        Err(_) => {
            last_error::set("internal engine panic (caught at the FFI boundary)");
            code::PANIC
        }
    }
}

fn guard_val<T, F: FnOnce() -> T>(default: T, f: F) -> T {
    match catch_unwind(AssertUnwindSafe(f)) {
        Ok(v) => v,
        Err(_) => {
            last_error::set("internal engine panic (caught at the FFI boundary)");
            default
        }
    }
}

fn fail(e: Error) -> i32 {
    last_error::set(&e.to_string());
    e.code()
}

unsafe fn require_empty_output(out: *mut LamFlowPacket) -> Result<(), Error> {
    if out.is_null() {
        return Err(Error::InvalidArg("output packet pointer is null".into()));
    }
    let packet = &*out;
    if !packet.owner.is_null() || !packet.payload.is_null() || packet.drop_fn.is_some() {
        return Err(Error::InvalidArg(
            "output packet must be empty before receiving".into(),
        ));
    }
    Ok(())
}

/// Store a response string in thread-local storage. Valid until the next call on this thread.
pub(super) fn store_thread_string(value: String) -> *const c_char {
    thread_local! {
        static RESPONSE: std::cell::RefCell<std::ffi::CString> =
            std::cell::RefCell::new(std::ffi::CString::default());
    }
    RESPONSE.with(|slot| {
        let mut slot = slot.borrow_mut();
        *slot = crate::runtime::diagnostic_cstring(&value);
        slot.as_ptr()
    })
}

fn to_status(r: crate::status::Result<()>) -> i32 {
    match r {
        Ok(()) => code::OK,
        Err(e) => fail(e),
    }
}

unsafe fn cstr<'a>(p: *const c_char) -> Option<&'a str> {
    if p.is_null() {
        return None;
    }
    CStr::from_ptr(p).to_str().ok()
}

unsafe fn ctx_ref<'a>(c: *const LamFlowContext) -> Option<&'a Context> {
    if c.is_null() {
        None
    } else {
        Some(&*(c as *const Context))
    }
}

unsafe fn ctx_mut<'a>(c: *mut LamFlowContext) -> Option<&'a mut Context> {
    if c.is_null() {
        None
    } else {
        Some(&mut *(c as *mut Context))
    }
}

unsafe fn contract_ref<'a>(c: *const LamFlowContract) -> Option<&'a Contract> {
    if c.is_null() {
        None
    } else {
        Some(&*(c as *const Contract))
    }
}

unsafe fn contract_mut<'a>(c: *mut LamFlowContract) -> Option<&'a mut Contract> {
    if c.is_null() {
        None
    } else {
        Some(&mut *(c as *mut Contract))
    }
}

// ---------------------------------------------------------------- 不透明句柄

#[repr(C)]
pub struct LamFlowGraph {
    _private: [u8; 0],
}
#[repr(C)]
pub struct LamFlowInput {
    _private: [u8; 0],
}
#[repr(C)]
pub struct LamFlowPoller {
    _private: [u8; 0],
}
#[repr(C)]
pub struct LamFlowKernelRunner {
    _private: [u8; 0],
}
#[repr(C)]
pub struct LamFlowContext {
    _private: [u8; 0],
}
#[repr(C)]
pub struct LamFlowContract {
    _private: [u8; 0],
}
#[repr(C)]
pub struct LamFlowMat {
    _private: [u8; 0],
}

/// The object behind an opaque C input handle; owns the same graph reference as Rust Input.
pub type InputHandle = Input;

pub struct KernelRunnerHandle {
    pub runner: KernelRunner,
}

// 按 API 域拆成子模块;`pub use` 把条目原样再导出,故 `lamflow::ffi::X` 路径不变。
mod context;
mod graph;
mod kernel;
mod kernel_runner;
mod mat;
mod packet;
mod plugin;

pub use context::*;
pub use graph::*;
pub use kernel::*;
pub use kernel_runner::*;
pub use mat::*;
pub use packet::*;
pub use plugin::*;
