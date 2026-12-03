//! Comicat core: the source plugin host (no source is built in), HTTP, the image cache, downloads
//! and the stores, behind a small JSON C ABI (`include/yomi_core.h`).
//!
//! `no_std` + `alloc` so one code path builds for both the desktop and the Switch
//! (`aarch64-nintendo-switch-freestanding`, which has no Rust std). Everything the OS provides
//! (threads, locks, files, clock, logging) comes from the small C++ host layer in
//! `src/host/host.cpp` through plain C functions, so no libc struct layouts cross the boundary.
//! HTTP goes through libcurl and HTML/XPath through libxml2, both called directly.
#![cfg_attr(not(any(test, feature = "testkit")), no_std)]

extern crate alloc;

mod cache;
mod cookies;
mod curl;
mod downloads;
mod ffi;
mod host;
mod http;
mod model;
mod net;
mod offline;
mod plugin;
mod pool;
mod ratelimit;
mod source;
mod storage;
mod stores;
mod sync;
mod util;
mod xml;

#[cfg(any(test, feature = "testkit"))]
mod test_host;
#[cfg(any(test, feature = "testkit"))]
pub mod testkit;
#[cfg(test)]
mod tests;

#[cfg(not(any(test, feature = "testkit")))]
#[global_allocator]
static ALLOC: host::Malloc = host::Malloc;

#[cfg(not(any(test, feature = "testkit")))]
#[panic_handler]
fn panic(info: &core::panic::PanicInfo) -> ! {
    host::log(host::LogLevel::Error, &alloc::format!("yomi-core panic: {info}"));
    host::abort()
}

/// The prebuilt `core` of a stable desktop toolchain is compiled with unwinding and refers to
/// this symbol; panics abort here, so it is never called. (The Switch build compiles `core`
/// itself with panic=abort and does not need it.)
#[cfg(not(any(test, feature = "testkit", target_os = "horizon", target_os = "vita")))]
#[no_mangle]
pub extern "C" fn rust_eh_personality() {}
