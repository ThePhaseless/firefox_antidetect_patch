/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

//! The WebGPU server's wgpu instance, without the host's environment.
//!
//! Two reads of the process environment decide what a page sees or how fast
//! it runs, and both go through this module with the stealth engine on:
//!
//! - `wgpu_server_new` builds its instance flags with
//!   `InstanceFlags::with_env()`, which reads seven `WGPU_*` variables:
//!   `WGPU_VALIDATION`, `WGPU_DEBUG`, `WGPU_DISCARD_HAL_LABELS`,
//!   `WGPU_ALLOW_UNDERLYING_NONCOMPLIANT_ADAPTER`, `WGPU_GPU_BASED_VALIDATION`,
//!   `WGPU_VALIDATION_INDIRECT_CALL` and `WGPU_STRICT_WEBGPU_COMPLIANCE`. A
//!   host value then decides which adapters a page can get (strict compliance,
//!   non-compliant adapters) and how they behave (validation layers).
//!   `StealthInstanceFlagsEnv::stealth_with_env` takes the place of
//!   `with_env()`: the flags are the ones of Mozilla's expression with no
//!   variable set. Mozilla's expression stays the only source of the flags,
//!   and its pref-driven `DISCARD_HAL_LABELS` still applies after it.
//! - `adapter_request_device` reads `WGPU_TRACE`: a directory there makes
//!   wgpu record every call of every device into it, which a page sees as a
//!   slowdown and the host as files written. `stealth_var_os` takes the place
//!   of `std::env::var_os` and answers none.
//!
//! With the engine off both fall through to what Mozilla's code does. The
//! other readers of the environment are out of a release build's path: the
//! backends and the backend options are built there without one,
//! `WGPU_CTS_XTASK` (wgpu-hal) is compiled only with debug assertions and the
//! lock observer of wgpu-core is a feature we do not build. The series'
//! prebuild check 13 is red on a new read in these sources.

extern "C" {
    fn stealth_webgpu_engine_active() -> bool;
}

/// `InstanceFlags::with_env()`, except with the stealth engine on.
pub(super) trait StealthInstanceFlagsEnv {
    fn stealth_with_env(self) -> Self;
}

impl StealthInstanceFlagsEnv for wgt::InstanceFlags {
    fn stealth_with_env(self) -> Self {
        // SAFETY: a plain C function that reads a pref.
        if unsafe { stealth_webgpu_engine_active() } {
            self
        } else {
            self.with_env()
        }
    }
}

/// `std::env::var_os`, except with the stealth engine on: nothing is set.
pub(super) fn stealth_var_os(name: &str) -> Option<std::ffi::OsString> {
    // SAFETY: a plain C function that reads a pref.
    if unsafe { stealth_webgpu_engine_active() } {
        None
    } else {
        std::env::var_os(name)
    }
}

/// For the gtest StealthWebGPUInstanceEnv: the flags of the instance of a
/// server built like the browser's, with the host's `WGPU_*` variables set
/// (`with_env`) or absent. The variables set include ones Firefox's path does
/// not read today (backend, power preference, DX12 compiler), so a future read
/// of them shows up too. They are removed again before returning.
#[no_mangle]
pub extern "C" fn stealth_wgpu_instance_flags(with_env: bool) -> u64 {
    const VARS: &[(&str, &str)] = &[
        ("WGPU_VALIDATION", "1"),
        ("WGPU_DEBUG", "1"),
        ("WGPU_DISCARD_HAL_LABELS", "1"),
        ("WGPU_ALLOW_UNDERLYING_NONCOMPLIANT_ADAPTER", "1"),
        ("WGPU_GPU_BASED_VALIDATION", "1"),
        ("WGPU_VALIDATION_INDIRECT_CALL", "1"),
        ("WGPU_STRICT_WEBGPU_COMPLIANCE", "0"),
        ("WGPU_BACKEND", "gl"),
        ("WGPU_POWER_PREF", "low"),
        ("WGPU_DX12_COMPILER", "fxc"),
    ];
    for (key, value) in VARS {
        if with_env {
            std::env::set_var(key, value);
        } else {
            std::env::remove_var(key);
        }
    }
    let server = super::wgpu_server_new(super::WebGPUParentPtr(core::ptr::null_mut()));
    // SAFETY: wgpu_server_new returns a Box it gave up.
    let server = unsafe { Box::from_raw(server) };
    let bits = server.instance().flags.bits() as u64;
    for (key, _) in VARS {
        std::env::remove_var(key);
    }
    bits
}

/// For the gtest StealthWebGPUInstanceEnv.WgpuTraceIsNeverRead: a server built
/// like the browser's gets an adapter (WARP on Windows, the bundled Vulkan
/// driver on Linux) and is asked for a device through `adapter_request_device`,
/// with `WGPU_TRACE` set to `trace_dir`. The variable is removed again before
/// returning. 0: no adapter; 1: the device request succeeded; 2: it failed
/// (after the trace directory is decided: still a request); 3: another OS.
#[no_mangle]
pub extern "C" fn stealth_wgpu_request_device_with_trace(
    trace_dir: *const std::os::raw::c_char,
) -> u32 {
    #[cfg(any(windows, target_os = "linux"))]
    {
        use wgpu_core_remote_types::id;
        // SAFETY: the caller passes a NUL-terminated path.
        let dir = unsafe { std::ffi::CStr::from_ptr(trace_dir) }
            .to_string_lossy()
            .into_owned();
        std::env::set_var("WGPU_TRACE", dir);
        let server = super::wgpu_server_new(super::WebGPUParentPtr(core::ptr::null_mut()));
        // SAFETY: wgpu_server_new returns a Box it gave up.
        let server = unsafe { Box::from_raw(server) };
        let adapter_id = id::AdapterId::zip(1, 1);
        let desc = wgpu_core_remote_types::RequestAdapterOptions {
            power_preference: wgt::PowerPreference::None,
            force_fallback_adapter: cfg!(windows),
        };
        let backends = if cfg!(windows) {
            wgt::Backends::DX12
        } else {
            wgt::Backends::VULKAN
        };
        let answer = if server.request_adapter(&desc, false, backends, adapter_id).is_err() {
            0
        } else {
            // SAFETY: the server and the adapter id are the ones just made.
            let requested = unsafe {
                super::adapter_request_device(
                    &server,
                    adapter_id,
                    wgpu_core_remote_types::DeviceDescriptor::default(),
                    id::DeviceId::zip(1, 1),
                    id::QueueId::zip(1, 1),
                )
            };
            if requested.is_ok() {
                1
            } else {
                2
            }
        };
        std::env::remove_var("WGPU_TRACE");
        answer
    }
    #[cfg(not(any(windows, target_os = "linux")))]
    {
        let _ = trace_dir;
        3
    }
}
