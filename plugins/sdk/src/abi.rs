//! The plugin side of the Comicat ABI (see the crate docs). Not meant to be used directly.

use std::sync::Mutex;

use serde_json::{json, Value};

use crate::{FilterState, Source};

pub const ABI_VERSION: i32 = 1;

#[cfg(target_arch = "wasm32")]
#[link(wasm_import_module = "comicat")]
extern "C" {
    fn host_call(ptr: i32, len: i32) -> i32;
    fn host_take(ptr: i32);
}

// Native builds (a plugin's own unit tests) have no host: host calls answer with an error.
#[cfg(not(target_arch = "wasm32"))]
unsafe fn host_call(_ptr: i32, _len: i32) -> i32 {
    -1
}
#[cfg(not(target_arch = "wasm32"))]
unsafe fn host_take(_ptr: i32) {}

/// Buffers the host asked for with `comicat_alloc`, kept alive until the next call starts.
static INPUTS: Mutex<Vec<Vec<u8>>> = Mutex::new(Vec::new());
static RESULT: Mutex<Vec<u8>> = Mutex::new(Vec::new());
static CURRENT: Mutex<Option<&'static dyn Source>> = Mutex::new(None);

pub fn alloc(len: i32) -> i32 {
    let mut b = vec![0u8; len.max(0) as usize];
    let p = b.as_mut_ptr() as i32;
    INPUTS.lock().unwrap().push(b);
    p
}

pub fn result_ptr() -> i32 {
    RESULT.lock().unwrap().as_ptr() as i32
}

/// Runs `f` with the source being called (None outside a call).
pub fn with_source<R>(f: impl FnOnce(&dyn Source) -> R) -> Option<R> {
    let s = *CURRENT.lock().unwrap();
    s.map(f)
}

pub fn frame(head: &Value, bytes: &[u8]) -> Vec<u8> {
    let h = serde_json::to_vec(head).unwrap_or_default();
    let mut out = Vec::with_capacity(4 + h.len() + bytes.len());
    out.extend_from_slice(&(h.len() as u32).to_le_bytes());
    out.extend_from_slice(&h);
    out.extend_from_slice(bytes);
    out
}

pub fn unframe(b: &[u8]) -> (Value, &[u8]) {
    if b.len() < 4 {
        return (Value::Null, &[]);
    }
    let n = u32::from_le_bytes([b[0], b[1], b[2], b[3]]) as usize;
    let n = n.min(b.len() - 4);
    let v = serde_json::from_slice(&b[4..4 + n]).unwrap_or(Value::Null);
    (v, &b[4 + n..])
}

/// Runs host operation `op`. Returns its JSON answer and raw bytes.
pub fn host(op: &str, mut args: Value, bytes: &[u8]) -> (Value, Vec<u8>) {
    if let Value::Object(m) = &mut args {
        m.insert("op".into(), Value::String(op.into()));
    }
    let req = frame(&args, bytes);
    let n = unsafe { host_call(req.as_ptr() as i32, req.len() as i32) };
    if n <= 0 {
        return (json!({ "error": "host unavailable" }), Vec::new());
    }
    let mut out = vec![0u8; n as usize];
    unsafe { host_take(out.as_mut_ptr() as i32) };
    let (v, rest) = unframe(&out);
    let rest = rest.to_vec();
    (v, rest)
}

fn page_of(v: &Value) -> u32 {
    v.get("page").and_then(Value::as_u64).unwrap_or(1).max(1) as u32
}

fn str_of<'a>(v: &'a Value, k: &str) -> &'a str {
    v.get(k).and_then(Value::as_str).unwrap_or("")
}

fn to_value<T: serde::Serialize>(r: crate::Result<T>) -> Result<Value, String> {
    r.and_then(|t| serde_json::to_value(t).map_err(|e| e.to_string()))
}

fn dispatch(src: &dyn Source, v: &Value) -> Result<Value, String> {
    match str_of(v, "m") {
        "info" => to_value(Ok(src.info())),
        "popular" => to_value(src.popular(page_of(v))),
        "latest" => to_value(src.latest(page_of(v))),
        "search" => {
            let filters: FilterState = v.get("filters").and_then(|f| serde_json::from_value(f.clone()).ok()).unwrap_or_default();
            to_value(src.search(page_of(v), str_of(v, "query"), &filters))
        }
        "details" => src.details(str_of(v, "url")).map(|(d, c)| json!({ "details": d, "chapters": c })),
        "pages" => to_value(src.pages(str_of(v, "url"))),
        "image_headers" => to_value(Ok(src.image_headers(str_of(v, "url")))),
        "image_rate" => to_value(Ok(src.image_rate(str_of(v, "url")))),
        m => Err(format!("plugin: unknown method {m}")),
    }
}

pub fn call(src: &'static dyn Source, ptr: i32, len: i32) -> i32 {
    let input = unsafe { std::slice::from_raw_parts(ptr as usize as *const u8, len.max(0) as usize) }.to_vec();
    INPUTS.lock().unwrap().clear();
    *CURRENT.lock().unwrap() = Some(src);
    let v: Value = serde_json::from_slice(&input).unwrap_or(Value::Null);
    let out = match dispatch(src, &v) {
        Ok(d) => json!({ "ok": d }),
        Err(e) => json!({ "err": e }),
    };
    *CURRENT.lock().unwrap() = None;
    let bytes = serde_json::to_vec(&out).unwrap_or_default();
    let n = bytes.len() as i32;
    *RESULT.lock().unwrap() = bytes;
    n
}
