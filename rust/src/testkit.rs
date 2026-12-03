//! Test harness shared by the core's own tests and by source plugin test suites (feature
//! `testkit`): a tiny HTTP server on 127.0.0.1, a fresh data dir per test, and helpers that drive
//! the core through its JSON ABI.

use std::collections::BTreeMap;
use std::io::{Read, Write};
use std::net::TcpListener;
use std::sync::{Arc, Mutex, MutexGuard, Once};
use std::time::{Duration, Instant};

use serde_json::{json, Value};

use crate::*;

pub use serde_json;

// ---------- harness -------------------------------------------------------------------------

/// Bytes of `<dir>/<path>`.
pub fn read_fixture(dir: &str, path: &str) -> Vec<u8> {
    std::fs::read(format!("{dir}/{path}")).unwrap_or_else(|e| panic!("fixture {dir}/{path}: {e}"))
}

#[derive(Clone, Debug)]
pub struct Req {
    pub method: String,
    pub path: String,
    pub query: String,
    pub headers: BTreeMap<String, String>,
    pub body: Vec<u8>,
}

impl Req {
    pub fn header(&self, k: &str) -> String {
        self.headers.get(k).cloned().unwrap_or_default()
    }
    pub fn qp(&self, k: &str) -> Option<String> {
        self.query.split('&').find_map(|kv| kv.strip_prefix(&format!("{k}=")).map(String::from))
    }
    pub fn cookie(&self, name: &str) -> Option<String> {
        self.header("cookie").split("; ").find_map(|c| c.strip_prefix(&format!("{name}=")).map(String::from))
    }
    pub fn form(&self) -> BTreeMap<String, String> {
        String::from_utf8_lossy(&self.body)
            .split('&')
            .filter_map(|kv| kv.split_once('=').map(|(k, v)| (k.to_string(), v.to_string())))
            .collect()
    }
}

pub struct Resp {
    pub status: u16,
    pub headers: Vec<(String, String)>,
    pub body: Vec<u8>,
}

impl Resp {
    pub fn new(status: u16, body: impl Into<Vec<u8>>) -> Resp {
        Resp { status, headers: Vec::new(), body: body.into() }
    }
    pub fn ok(body: impl Into<Vec<u8>>) -> Resp {
        Resp::new(200, body)
    }
    pub fn json(v: &Value) -> Resp {
        Resp::ok(v.to_string()).header("Content-Type", "application/json")
    }
    pub fn header(mut self, k: &str, v: &str) -> Resp {
        self.headers.push((k.to_string(), v.to_string()));
        self
    }
    pub fn not_found() -> Resp {
        Resp::new(404, "not found")
    }
}

pub struct Server {
    pub base: String,
    pub log: Arc<Mutex<Vec<Req>>>,
}

impl Server {
    pub fn hits(&self, path: &str) -> usize {
        self.log.lock().unwrap().iter().filter(|r| r.path == path).count()
    }
    pub fn paths(&self) -> Vec<String> {
        self.log.lock().unwrap().iter().map(|r| r.path.clone()).collect()
    }
    pub fn requests(&self) -> Vec<Req> {
        self.log.lock().unwrap().clone()
    }
    pub fn clear(&self) {
        self.log.lock().unwrap().clear();
    }
    pub fn port(&self) -> String {
        self.base.rsplit(':').next().unwrap().to_string()
    }
}

/// An HTTP/1.1 server on a free port; `handler` answers every request.
pub fn serve(handler: impl Fn(&Req) -> Resp + Send + Sync + 'static) -> Server {
    let l = TcpListener::bind("127.0.0.1:0").unwrap();
    let base = format!("http://{}", l.local_addr().unwrap());
    let log: Arc<Mutex<Vec<Req>>> = Arc::new(Mutex::new(Vec::new()));
    let handler = Arc::new(handler);
    let log2 = log.clone();
    std::thread::spawn(move || {
        for stream in l.incoming().flatten() {
            let handler = handler.clone();
            let log = log2.clone();
            std::thread::spawn(move || {
                let mut s = stream;
                let mut buf = Vec::new();
                let mut tmp = [0u8; 4096];
                let head_end = loop {
                    if let Some(p) = buf.windows(4).position(|w| w == b"\r\n\r\n") {
                        break p;
                    }
                    match s.read(&mut tmp) {
                        Ok(0) | Err(_) => return,
                        Ok(n) => buf.extend_from_slice(&tmp[..n]),
                    }
                };
                let head = String::from_utf8_lossy(&buf[..head_end]).to_string();
                let mut lines = head.split("\r\n");
                let first = lines.next().unwrap_or("");
                let mut it = first.split_whitespace();
                let method = it.next().unwrap_or("").to_string();
                let target = it.next().unwrap_or("/").to_string();
                let (path, query) = match target.split_once('?') {
                    Some((p, q)) => (p.to_string(), q.to_string()),
                    None => (target.clone(), String::new()),
                };
                let mut headers = BTreeMap::new();
                for l in lines {
                    if let Some((k, v)) = l.split_once(':') {
                        headers.insert(k.trim().to_ascii_lowercase(), v.trim().to_string());
                    }
                }
                let len: usize = headers.get("content-length").and_then(|v| v.parse().ok()).unwrap_or(0);
                let mut body = buf[head_end + 4..].to_vec();
                while body.len() < len {
                    match s.read(&mut tmp) {
                        Ok(0) | Err(_) => break,
                        Ok(n) => body.extend_from_slice(&tmp[..n]),
                    }
                }
                let req = Req { method, path, query, headers, body };
                log.lock().unwrap().push(req.clone());
                let r = handler(&req);
                let mut out = format!("HTTP/1.1 {} X\r\nContent-Length: {}\r\nConnection: close\r\n", r.status, r.body.len());
                for (k, v) in &r.headers {
                    out.push_str(&format!("{k}: {v}\r\n"));
                }
                out.push_str("\r\n");
                let _ = s.write_all(out.as_bytes());
                let _ = s.write_all(&r.body);
            });
        }
    });
    Server { base, log }
}

pub static LOCK: Mutex<()> = Mutex::new(());
pub static ONCE: Once = Once::new();

pub struct T {
    pub _g: MutexGuard<'static, ()>,
    pub dir: String,
}

/// Serialises the tests (the core keeps global state), gives each a fresh data dir and
/// shrinks every rate-limit window.
pub fn setup(name: &str) -> T {
    let g = LOCK.lock().unwrap_or_else(|e| e.into_inner());
    ONCE.call_once(|| {
        std::env::set_var("NO_PROXY", "*");
        std::env::set_var("no_proxy", "*");
        std::env::remove_var("YOMI_DUMP_DIR");
    });
    let dir = std::env::temp_dir().join(format!("yomi-core-test-{}-{name}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    let dir = dir.to_string_lossy().to_string();
    ffi::init(&dir, None);
    ratelimit::set_scale_pct(5);
    cache::set_limit(300 * 1024 * 1024);
    T { _g: g, dir }
}

/// A fresh process start on the same data dir (reloads every store from disk).
pub fn restart(t: &T) {
    ffi::init(&t.dir, None);
}

pub fn unwrap_envelope(s: &str) -> Result<Value, String> {
    let e: Value = serde_json::from_str(s).unwrap();
    if e["ok"].as_bool() == Some(true) { Ok(e["data"].clone()) } else { Err(e["error"].as_str().unwrap_or("?").to_string()) }
}

pub fn call(v: Value) -> Result<Value, String> {
    unwrap_envelope(&ffi::call(Ok(v)))
}

pub fn request(v: Value) -> Result<Value, String> {
    let id = ffi::request(Ok(v));
    assert!(id > 0);
    let start = Instant::now();
    loop {
        if let Some(s) = ffi::poll(id) {
            return unwrap_envelope(&s);
        }
        assert!(start.elapsed() < Duration::from_secs(60), "request timed out");
        std::thread::sleep(Duration::from_millis(5));
    }
}

pub fn settings(patch: Value) {
    call(json!({"cmd": "settings_set", "settings": patch})).unwrap();
}

pub fn wait_for(what: &str, secs: u64, mut f: impl FnMut() -> bool) {
    let start = Instant::now();
    while !f() {
        assert!(start.elapsed() < Duration::from_secs(secs), "timed out waiting for {what}");
        std::thread::sleep(Duration::from_millis(20));
    }
}

pub fn jpeg(n: usize) -> Vec<u8> {
    let mut v = vec![0xff, 0xd8, 0xff, 0xe0];
    v.extend((0..n).map(|i| (i % 251) as u8));
    v
}

/// Installs a source plugin (the bytes of a `.wasm`) into the current data dir.
/// Returns its id.
pub fn install_plugin(bytes: &[u8]) -> String {
    plugin::install_bytes(bytes).unwrap_or_else(|e| panic!("install plugin: {e}")).id
}

/// Sets a setting of an installed plugin.
pub fn plugin_setting(id: &str, key: &str, value: &str) {
    call(json!({"cmd": "plugin_setting_set", "id": id, "key": key, "value": value})).unwrap();
}
