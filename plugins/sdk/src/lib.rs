//! SDK for Comicat (漫猫) source plugins.
//!
//! Comicat ships without any manga source. A source is a WebAssembly module the user installs
//! from a source repository they choose (设置 → 漫画源). This crate is everything a source needs:
//! implement [`Source`], call [`export_source!`], and build with
//! `cargo build --release --target wasm32-unknown-unknown` (crate-type `cdylib`).
//!
//! The plugin runs inside Comicat's interpreter and can only reach the outside world through the
//! host functions wrapped here: HTTP ([`http`]), HTML/XPath ([`xml`], parsed by the host's
//! libxml2), per-source settings and cookies, logging and the clock.
//!
//! # ABI (version 1)
//!
//! Exports: `comicat_abi() -> i32` (1), `comicat_alloc(len) -> ptr`, `comicat_call(ptr, len) ->
//! len` and `comicat_result() -> ptr`. A call's input is the JSON `{"m": method, ...args}`; its
//! result, read from `comicat_result()`, is `{"ok": value}` or `{"err": "message"}`.
//!
//! Imports (module `comicat`): `host_call(ptr, len) -> len` runs a host operation and keeps its
//! result, `host_take(ptr)` copies that result into plugin memory. Both directions use a frame:
//! a little-endian u32 JSON length, the JSON, then raw bytes (an HTTP body, an HTML page).

extern crate alloc;

pub mod http;
pub mod model;
pub mod net;
pub mod util;
pub mod xml;

#[doc(hidden)]
pub mod abi;

pub use model::*;
use serde::Serialize;
use serde_json::{json, Value};

/// Rate limit for requests to one host: at most `permits` requests in any `period_ms` window.
#[derive(Clone, Copy, Debug, Serialize)]
pub struct Rate {
    pub permits: u32,
    pub period_ms: u32,
}

/// A user-editable setting of a source, shown in Comicat under 设置 → 漫画源 → the source.
#[derive(Clone, Debug, Serialize)]
pub struct SettingDef {
    pub key: String,
    pub title: String,
    /// "text" or "bool".
    pub kind: String,
    pub default: String,
    /// Shown under the setting / as the keyboard prompt.
    pub hint: String,
}

impl SettingDef {
    pub fn text(key: &str, title: &str, default: &str, hint: &str) -> Self {
        SettingDef { key: key.into(), title: title.into(), kind: "text".into(), default: default.into(), hint: hint.into() }
    }
    pub fn boolean(key: &str, title: &str, default: bool, hint: &str) -> Self {
        let d = if default { "true" } else { "false" };
        SettingDef { key: key.into(), title: title.into(), kind: "bool".into(), default: d.into(), hint: hint.into() }
    }
}

/// What Comicat lists about a source.
#[derive(Clone, Debug, Serialize)]
pub struct SourceInfo {
    /// Stable id (`[a-z0-9_-]+`): library entries, history and downloads are keyed by it.
    pub id: String,
    pub name: String,
    pub version: String,
    /// Hidden unless the user turns on 18+ sources.
    pub nsfw: bool,
    pub filters: Vec<FilterDef>,
    pub settings: Vec<SettingDef>,
    /// Image servers want HTTP/1.1 only.
    pub force_http11: bool,
}

/// One manga source. Errors are readable messages that the UI shows as they are.
pub trait Source: Sync {
    fn info(&self) -> SourceInfo;
    fn popular(&self, page: u32) -> Result<MangaPage>;
    fn latest(&self, page: u32) -> Result<MangaPage>;
    fn search(&self, page: u32, query: &str, filters: &FilterState) -> Result<MangaPage>;
    fn details(&self, manga_url: &str) -> Result<(MangaDetails, Vec<Chapter>)>;
    fn pages(&self, chapter_url: &str) -> Result<Vec<PageImage>>;
    /// Headers (UA, Referer, ...) an image download needs.
    fn image_headers(&self, image_url: &str) -> Vec<(String, String)>;
    /// Rate limit for image downloads (None = unlimited).
    fn image_rate(&self, _image_url: &str) -> Option<Rate> {
        None
    }
}

// ---------- host services ---------------------------------------------------------------------

/// The value of one of this source's settings: what the user entered, or the default declared
/// in [`SourceInfo::settings`].
pub fn setting(key: &str) -> String {
    let (v, _) = abi::host("setting_get", json!({ "key": key }), &[]);
    match v.get("value").and_then(Value::as_str) {
        Some(s) => s.to_string(),
        None => abi::with_source(|s| s.info().settings.into_iter().find(|d| d.key == key).map(|d| d.default)).flatten().unwrap_or_default(),
    }
}

/// Saves a setting (e.g. a new domain the source discovered).
pub fn set_setting(key: &str, value: &str) {
    abi::host("setting_set", json!({ "key": key, "value": value }), &[]);
}

/// A cookie of this source's jar.
pub fn cookie(host: &str, name: &str) -> Option<String> {
    let (v, _) = abi::host("cookie_get", json!({ "host": host, "name": name }), &[]);
    v.get("value").and_then(Value::as_str).map(String::from)
}

pub fn log(msg: &str) {
    abi::host("log", json!({ "level": 2, "msg": msg }), &[]);
}

pub fn debug(msg: &str) {
    abi::host("log", json!({ "level": 3, "msg": msg }), &[]);
}

/// Milliseconds since an arbitrary start (monotonic).
pub fn now_ms() -> u64 {
    abi::host("time", json!({}), &[]).0.get("now_ms").and_then(Value::as_u64).unwrap_or(0)
}

pub fn unix_secs() -> i64 {
    abi::host("time", json!({}), &[]).0.get("unix_secs").and_then(Value::as_i64).unwrap_or(0)
}

/// Resolves a (possibly relative) URL against the page it came from; empty stays empty.
pub fn abs_url(page_url: &str, u: &str) -> String {
    let u = u.trim();
    if u.is_empty() {
        return String::new();
    }
    http::url_resolve(page_url, u)
}

/// Turns a possibly absolute URL into what Comicat should keep: a path when it points at `base`
/// (so a library entry survives a domain change), the full URL otherwise.
pub fn rel_url(url: &str, base: &str) -> String {
    let o = util::url_origin(url);
    if !o.is_empty() && (o == util::url_origin(base) || util::url_host(&o).trim_start_matches("www.") == util::url_host(base).trim_start_matches("www.")) {
        let p = util::strip_origin(url);
        return if p.is_empty() { String::from("/") } else { p };
    }
    String::from(url)
}

/// Exports a [`Source`] as the plugin's entry points. Use once, in the plugin's `lib.rs`:
///
/// ```ignore
/// struct MySource;
/// impl comicat_plugin::Source for MySource { ... }
/// comicat_plugin::export_source!(MySource);
/// ```
#[macro_export]
macro_rules! export_source {
    ($src:expr) => {
        static __COMICAT_SOURCE: &dyn $crate::Source = &$src;

        #[no_mangle]
        pub extern "C" fn comicat_abi() -> i32 {
            $crate::abi::ABI_VERSION
        }

        #[no_mangle]
        pub extern "C" fn comicat_alloc(len: i32) -> i32 {
            $crate::abi::alloc(len)
        }

        #[no_mangle]
        pub extern "C" fn comicat_call(ptr: i32, len: i32) -> i32 {
            $crate::abi::call(__COMICAT_SOURCE, ptr, len)
        }

        #[no_mangle]
        pub extern "C" fn comicat_result() -> i32 {
            $crate::abi::result_ptr()
        }
    };
}
