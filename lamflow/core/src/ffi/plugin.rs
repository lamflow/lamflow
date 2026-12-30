//! C ABI: dynamic Plugin ABI v3 / Core ABI v6 host entry points.
//!
//! Backs `lamflow_load_plugin`, `lamflow_load_plugin_ex`, and `lamflow_verify_plugin` declared
//! in `include/lamflow/flow.h`. All error diagnostics are written to `lamflow_last_error`.
#![allow(clippy::missing_safety_doc)]

use std::ffi::{c_char, CStr};
use std::path::Path;

use crate::plugin_compat::{self, HOST_RUNTIME_VERSION};
use crate::plugin_host::{self, LoadPluginOptions};
use crate::status::{code, Error};

use super::*;

pub const LAMFLOW_LOAD_PLUGIN_DEFAULT: u32 = 0;
pub const LAMFLOW_LOAD_PLUGIN_USE_DEFAULT_SEARCH: u32 = 1;

unsafe fn plugin_path<'a>(path: *const c_char) -> Result<&'a Path, Error> {
    if path.is_null() {
        return Err(Error::InvalidArg(
            "kernel plugin path must not be empty".into(),
        ));
    }
    #[cfg(unix)]
    {
        use std::ffi::OsStr;
        use std::os::unix::ffi::OsStrExt;
        let bytes = CStr::from_ptr(path).to_bytes();
        if bytes.is_empty() {
            return Err(Error::InvalidArg(
                "kernel plugin path must not be empty".into(),
            ));
        }
        Ok(Path::new(OsStr::from_bytes(bytes)))
    }
    #[cfg(not(unix))]
    {
        let Ok(text) = CStr::from_ptr(path).to_str() else {
            return Err(Error::InvalidArg(
                "kernel plugin path is not valid UTF-8".into(),
            ));
        };
        if text.is_empty() {
            return Err(Error::InvalidArg(
                "kernel plugin path must not be empty".into(),
            ));
        }
        Ok(Path::new(text))
    }
}

const HOST_RUNTIME_VERSION_CSTR: &CStr = {
    match CStr::from_bytes_with_nul(concat!(env!("CARGO_PKG_VERSION"), "\0").as_bytes()) {
        Ok(c) => c,
        Err(_) => panic!("CARGO_PKG_VERSION must not contain NUL bytes"),
    }
};

#[no_mangle]
pub extern "C" fn lamflow_runtime_version() -> *const c_char {
    let _ = HOST_RUNTIME_VERSION;
    HOST_RUNTIME_VERSION_CSTR.as_ptr()
}

#[no_mangle]
pub extern "C" fn lamflow_host_features() -> u64 {
    plugin_compat::host_feature_mask()
}

#[no_mangle]
pub unsafe extern "C" fn lamflow_load_plugin(path: *const c_char) -> i32 {
    lamflow_load_plugin_ex(path, LAMFLOW_LOAD_PLUGIN_DEFAULT)
}

#[no_mangle]
pub unsafe extern "C" fn lamflow_load_plugin_ex(path: *const c_char, flags: u32) -> i32 {
    guard(|| {
        if (flags & !LAMFLOW_LOAD_PLUGIN_USE_DEFAULT_SEARCH) != 0 {
            return fail(Error::InvalidArg(format!(
                "unknown lamflow_load_plugin_ex flags: {flags:#x}"
            )));
        }
        let path = match plugin_path(path) {
            Ok(p) => p,
            Err(e) => return fail(e),
        };
        let options = LoadPluginOptions {
            use_default_dll_search: (flags & LAMFLOW_LOAD_PLUGIN_USE_DEFAULT_SEARCH) != 0,
            skip_non_plugin_dlls_on_windows: false,
        };
        to_status(plugin_host::load_plugin_with_options(path, options))
    })
}

#[no_mangle]
pub unsafe extern "C" fn lamflow_verify_plugin(
    path: *const c_char,
    plugin_abi_out: *mut u32,
    core_abi_out: *mut u32,
) -> i32 {
    guard(|| {
        let path = match plugin_path(path) {
            Ok(p) => p,
            Err(e) => return fail(e),
        };
        match plugin_host::verify_plugin(path) {
            Ok(info) => {
                if !plugin_abi_out.is_null() {
                    *plugin_abi_out = info.plugin_abi;
                }
                if !core_abi_out.is_null() {
                    *core_abi_out = info.core_abi;
                }
                code::OK
            }
            Err(e) => fail(e),
        }
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::runtime::last_error;

    #[test]
    fn c_abi_plugin_entry_points_validate_null_empty_and_unknown_flags() {
        let rc = unsafe { lamflow_load_plugin(std::ptr::null()) };
        assert_eq!(rc, code::INVALID_ARG);
        assert!(last_error::take().contains("must not be empty"));

        let rc = unsafe { lamflow_load_plugin(c"".as_ptr()) };
        assert_eq!(rc, code::INVALID_ARG);
        assert!(last_error::take().contains("must not be empty"));

        let rc = unsafe { lamflow_load_plugin_ex(c"/nonexistent".as_ptr(), 0x8000) };
        assert_eq!(rc, code::INVALID_ARG);
        assert!(last_error::take().contains("unknown lamflow_load_plugin_ex flags"));

        let mut plugin_abi = 99u32;
        let mut core_abi = 99u32;
        let rc = unsafe { lamflow_verify_plugin(std::ptr::null(), &mut plugin_abi, &mut core_abi) };
        assert_eq!(rc, code::INVALID_ARG);
        assert_eq!(plugin_abi, 99);
        assert_eq!(core_abi, 99);
    }

    #[test]
    fn c_abi_runtime_version_and_host_features_match_core_compat() {
        let ver = unsafe { CStr::from_ptr(lamflow_runtime_version()) }
            .to_str()
            .unwrap();
        assert_eq!(ver, crate::plugin_compat::HOST_RUNTIME_VERSION);
        assert_eq!(
            lamflow_host_features(),
            crate::plugin_compat::HOST_SUPPORTED_FEATURE_MASK
        );
        assert_ne!(
            lamflow_host_features() & crate::plugin_compat::HOST_FEATURE_KERNEL_HOOKS,
            0
        );
        assert_ne!(
            lamflow_host_features() & crate::plugin_compat::HOST_FEATURE_GPU_BUFFER_V1,
            0
        );
    }
}
