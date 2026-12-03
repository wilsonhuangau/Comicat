//! HTTP over libcurl: page/API fetches and resumable file downloads.
#![allow(dead_code)]

use alloc::boxed::Box;
use alloc::sync::Arc;
use alloc::collections::BTreeMap;
use alloc::format;
use alloc::string::{String, ToString};
use alloc::vec::Vec;
use core::ffi::{c_char, c_int, c_long, c_void};
use core::ptr;
use core::sync::atomic::AtomicBool;

use crate::curl::*;
use crate::host::{self, cstr, from_cstr};
use crate::sync::{Lazy, Mutex};
use crate::util::DEFAULT_UA;

pub type Headers = BTreeMap<String, String>;

pub struct Request {
    pub method: String,
    pub url: String,
    pub headers: Headers,
    pub body: Vec<u8>,
    pub timeout_sec: i64,
    /// Force HTTP/1.1 (some WAFs only accept browser-shaped requests).
    pub http11: bool,
    /// Set to true to abort the transfer.
    pub cancel: Option<Arc<AtomicBool>>,
}

impl Request {
    pub fn get(url: &str) -> Self {
        Request {
            method: String::from("GET"),
            url: String::from(url),
            headers: Headers::new(),
            body: Vec::new(),
            timeout_sec: 20,
            http11: false,
            cancel: None,
        }
    }
    pub fn post_form(url: &str, form: &[(&str, &str)]) -> Self {
        let mut r = Request::get(url);
        r.method = String::from("POST");
        let body: Vec<String> =
            form.iter().map(|(k, v)| format!("{}={}", crate::util::url_encode_component(k), crate::util::url_encode_component(v))).collect();
        r.body = body.join("&").into_bytes();
        r.headers.insert(String::from("Content-Type"), String::from("application/x-www-form-urlencoded"));
        r
    }
}

#[derive(Default)]
pub struct Response {
    pub status: i64,
    pub body: Vec<u8>,
    pub effective_url: String,
    pub error: String,
    /// Final response headers (names lower-cased).
    pub headers: Vec<(String, String)>,
    /// Every Set-Cookie line of the whole redirect chain.
    pub set_cookies: Vec<String>,
}

impl Response {
    pub fn header(&self, name: &str) -> Option<&str> {
        self.headers.iter().find(|(k, _)| k == name).map(|(_, v)| v.as_str())
    }
    pub fn ok(&self) -> bool {
        self.error.is_empty() && self.status >= 200 && self.status < 400
    }
    pub fn text(&self) -> String {
        String::from_utf8_lossy(&self.body).into_owned()
    }
}

// One cookie jar shared by every request, so anti-bot cookies set by a JS redirect survive
// into the next request.
struct Share {
    handle: *mut c_void,
    locks: Vec<*mut c_void>,
}
unsafe impl Send for Share {}
unsafe impl Sync for Share {}

extern "C" fn share_lock(_: *mut Curl, data: c_int, _: c_int, _: *mut c_void) {
    unsafe { host::yomi_host_mutex_lock(SHARE.locks[data as usize]) }
}
extern "C" fn share_unlock(_: *mut Curl, data: c_int, _: *mut c_void) {
    unsafe { host::yomi_host_mutex_unlock(SHARE.locks[data as usize]) }
}

static SHARE: Lazy<Share> = Lazy::new(|| unsafe {
    curl_global_init(CURL_GLOBAL_DEFAULT);
    let locks = (0..CURL_LOCK_DATA_LAST).map(|_| host::yomi_host_mutex_new()).collect();
    let h = curl_share_init();
    curl_share_setopt(h, CURLSHOPT_LOCKFUNC, share_lock as LockFn);
    curl_share_setopt(h, CURLSHOPT_UNLOCKFUNC, share_unlock as UnlockFn);
    curl_share_setopt(h, CURLSHOPT_SHARE, CURL_LOCK_DATA_COOKIE as c_long);
    curl_share_setopt(h, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS as c_long);
    Share { handle: h, locks }
});

static CACERT: Mutex<Option<String>> = Mutex::new(None);

/// CA bundle for HTTPS verification (`yomi_init`); empty or None keeps the platform default.
pub fn set_cacert(path: Option<&str>) {
    *CACERT.lock() = path.filter(|p| !p.is_empty()).map(String::from);
}

static ABORT: core::sync::atomic::AtomicBool = core::sync::atomic::AtomicBool::new(false);

/// Makes every transfer in flight (and later ones) fail fast; used when the app quits.
pub fn abort_all() {
    ABORT.store(true, core::sync::atomic::Ordering::SeqCst);
}

fn aborted() -> bool {
    ABORT.load(core::sync::atomic::Ordering::SeqCst)
}

/// Transfers inside curl_easy_perform right now.
static INFLIGHT: core::sync::atomic::AtomicUsize = core::sync::atomic::AtomicUsize::new(0);
/// Transfers running at once (see `Easy::perform`).
static ACTIVE: core::sync::atomic::AtomicUsize = core::sync::atomic::AtomicUsize::new(0);
const MAX_ACTIVE: usize = if cfg!(any(target_os = "horizon", target_os = "vita")) { 12 } else { 32 };
const CURLE_SSL_CONNECT_ERROR: c_int = 35;

/// Quitting: aborts every transfer and waits up to `timeout_ms` until no thread is inside
/// curl any more. libnx closes the socket service right after the app returns from main();
/// a thread still in a socket call then crashes (poll on a closed socket) or hangs that
/// shutdown. Returns false if transfers were still running at the timeout (e.g. a blocking
/// DNS lookup curl cannot interrupt).
pub fn shutdown(timeout_ms: u32) -> bool {
    abort_all();
    let deadline = crate::host::now_ms() + timeout_ms as u64;
    while INFLIGHT.load(core::sync::atomic::Ordering::SeqCst) > 0 {
        if crate::host::now_ms() >= deadline {
            return false;
        }
        crate::host::sleep_ms(10);
    }
    true
}

extern "C" fn abort_check(_: *mut c_void, _: i64, _: i64, _: i64, _: i64) -> c_int {
    aborted() as c_int
}

pub fn global_init() {
    let _ = SHARE.handle;
}

fn strerror(code: c_int) -> String {
    unsafe { from_cstr(curl_easy_strerror(code)) }
}

/// An easy handle plus the C strings it points at (they must outlive perform()).
struct Easy {
    h: *mut Curl,
    keep: Vec<Vec<u8>>,
    headers: *mut c_void,
}

impl Easy {
    fn new(url: &str, timeout_sec: i64) -> Option<Easy> {
        let share = SHARE.handle;
        let h = unsafe { curl_easy_init() };
        if h.is_null() {
            return None;
        }
        let mut e = Easy { h, keep: Vec::new(), headers: ptr::null_mut() };
        e.set_str(CURLOPT_URL, url);
        e.set_long(CURLOPT_FOLLOWLOCATION, 1);
        e.set_long(CURLOPT_MAXREDIRS, 8);
        // Cookies are handled by `net` (per source), not by libcurl's cookie engine.
        e.set_str(CURLOPT_ACCEPT_ENCODING, "");
        e.set_long(CURLOPT_CONNECTTIMEOUT, 10);
        e.set_long(CURLOPT_NOSIGNAL, 1);
        e.set_ptr(CURLOPT_SHARE, share);
        if timeout_sec > 0 {
            e.set_long(CURLOPT_TIMEOUT, timeout_sec as c_long);
        }
        if let Some(ca) = CACERT.lock().clone() {
            e.set_str(CURLOPT_CAINFO, &ca);
        } else if cfg!(any(target_os = "horizon", target_os = "vita")) {
            // No CA bundle given: homebrew clients on the Switch (and the Vita) skip verification.
            e.set_long(CURLOPT_SSL_VERIFYPEER, 0);
            e.set_long(CURLOPT_SSL_VERIFYHOST, 0);
        }
        if cfg!(target_os = "horizon") {
            e.set_long(CURLOPT_BUFFERSIZE, 128 * 1024);
        }
        Some(e)
    }
    fn set_long(&mut self, opt: c_int, v: c_long) {
        unsafe { curl_easy_setopt(self.h, opt, v) };
    }
    fn set_ptr(&mut self, opt: c_int, p: *mut c_void) {
        unsafe { curl_easy_setopt(self.h, opt, p) };
    }
    fn set_str(&mut self, opt: c_int, s: &str) {
        let c = cstr(s);
        unsafe { curl_easy_setopt(self.h, opt, c.as_ptr() as *const c_char) };
        self.keep.push(c);
    }
    fn set_headers(&mut self, h: &Headers) {
        let mut has_ua = false;
        for (k, v) in h {
            if v.is_empty() {
                continue;
            }
            if k.eq_ignore_ascii_case("user-agent") {
                has_ua = true;
            }
            let line = cstr(&format!("{k}: {v}"));
            self.headers = unsafe { curl_slist_append(self.headers, line.as_ptr() as *const c_char) };
        }
        if !has_ua {
            let line = cstr(&format!("User-Agent: {DEFAULT_UA}"));
            self.headers = unsafe { curl_slist_append(self.headers, line.as_ptr() as *const c_char) };
        }
        let list = self.headers;
        self.set_ptr(CURLOPT_HTTPHEADER, list);
    }
    fn perform(&mut self) -> c_int {
        use core::sync::atomic::Ordering::SeqCst;
        // A cap on transfers at once (sockets and memory on the Switch). devkitPro's curl did TLS
        // through the system ssl service (~8 connections per app, then "SSL connect error");
        // curl is now built on mbedTLS (tools/build_curl_switch.sh); the retry stays for flaky
        // handshakes.
        loop {
            if aborted() {
                return CURLE_ABORTED_BY_CALLBACK;
            }
            let n = ACTIVE.load(SeqCst);
            if n < MAX_ACTIVE && ACTIVE.compare_exchange(n, n + 1, SeqCst, SeqCst).is_ok() {
                break;
            }
            host::sleep_ms(10);
        }
        INFLIGHT.fetch_add(1, SeqCst);
        // After shutdown() started, no new transfer may begin (it checks INFLIGHT, then this).
        let mut rc = if aborted() { CURLE_ABORTED_BY_CALLBACK } else { unsafe { curl_easy_perform(self.h) } };
        for wait in [400, 1500] {
            if rc != CURLE_SSL_CONNECT_ERROR || aborted() {
                break;
            }
            host::sleep_ms(wait);
            rc = unsafe { curl_easy_perform(self.h) };
        }
        INFLIGHT.fetch_sub(1, SeqCst);
        ACTIVE.fetch_sub(1, SeqCst);
        rc
    }
    fn status(&self) -> i64 {
        let mut s: c_long = 0;
        unsafe { curl_easy_getinfo(self.h, CURLINFO_RESPONSE_CODE, &mut s as *mut c_long) };
        s as i64
    }
    fn effective_url(&self) -> Option<String> {
        let mut p: *const c_char = ptr::null();
        unsafe { curl_easy_getinfo(self.h, CURLINFO_EFFECTIVE_URL, &mut p as *mut *const c_char) };
        if p.is_null() { None } else { Some(unsafe { from_cstr(p) }) }
    }
}

impl Drop for Easy {
    fn drop(&mut self) {
        unsafe {
            curl_easy_cleanup(self.h);
            if !self.headers.is_null() {
                curl_slist_free_all(self.headers);
            }
        }
    }
}

extern "C" fn write_vec(p: *const c_char, size: usize, n: usize, ud: *mut c_void) -> usize {
    let v = unsafe { &mut *(ud as *mut Vec<u8>) };
    v.extend_from_slice(unsafe { core::slice::from_raw_parts(p as *const u8, size * n) });
    size * n
}

extern "C" fn write_file(p: *const c_char, size: usize, n: usize, ud: *mut c_void) -> usize {
    unsafe { host::yomi_host_fwrite(ud, p as *const c_void, size * n) }
}

struct HeaderSink {
    headers: Vec<(String, String)>,
    set_cookies: Vec<String>,
}

extern "C" fn write_header(p: *const c_char, size: usize, n: usize, ud: *mut c_void) -> usize {
    let sink = unsafe { &mut *(ud as *mut HeaderSink) };
    let line = String::from_utf8_lossy(unsafe { core::slice::from_raw_parts(p as *const u8, size * n) }).into_owned();
    let line = line.trim_end_matches(['\r', '\n']);
    if line.starts_with("HTTP/") {
        sink.headers.clear(); // a new response (redirect hop): keep only the last one's headers
    } else if let Some(c) = line.find(':') {
        let name = line[..c].trim().to_ascii_lowercase();
        let value = String::from(line[c + 1..].trim());
        if name == "set-cookie" {
            sink.set_cookies.push(value.clone());
        }
        sink.headers.push((name, value));
    }
    size * n
}

struct Cancel(Option<Arc<AtomicBool>>);

extern "C" fn abort_check_req(p: *mut c_void, _: i64, _: i64, _: i64, _: i64) -> c_int {
    let c = unsafe { &*(p as *const Cancel) };
    let stop = c.0.as_ref().map(|f| f.load(core::sync::atomic::Ordering::SeqCst)).unwrap_or(false);
    (stop || aborted()) as c_int
}

pub fn fetch(req: &Request) -> Response {
    let mut res = Response::default();
    let Some(mut e) = Easy::new(&req.url, req.timeout_sec) else {
        res.error = String::from("curl init failed");
        return res;
    };
    if req.http11 {
        e.set_long(CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1);
    }
    e.set_headers(&req.headers);
    if req.method == "POST" {
        e.set_long(CURLOPT_POST, 1);
        e.set_long(CURLOPT_POSTFIELDSIZE, req.body.len() as c_long);
        e.set_ptr(CURLOPT_POSTFIELDS, req.body.as_ptr() as *mut c_void);
    }
    let mut body: Vec<u8> = Vec::new();
    let mut sink = HeaderSink { headers: Vec::new(), set_cookies: Vec::new() };
    let cancel = Cancel(req.cancel.clone());
    e.set_ptr(CURLOPT_XFERINFOFUNCTION, abort_check_req as XferFn as *mut c_void);
    e.set_ptr(CURLOPT_XFERINFODATA, &cancel as *const Cancel as *mut c_void);
    e.set_long(CURLOPT_NOPROGRESS, 0);
    e.set_ptr(CURLOPT_WRITEFUNCTION, write_vec as WriteFn as *mut c_void);
    e.set_ptr(CURLOPT_WRITEDATA, &mut body as *mut Vec<u8> as *mut c_void);
    e.set_ptr(CURLOPT_HEADERFUNCTION, write_header as WriteFn as *mut c_void);
    e.set_ptr(CURLOPT_HEADERDATA, &mut sink as *mut HeaderSink as *mut c_void);
    let rc = e.perform();
    if rc != CURLE_OK {
        res.error = strerror(rc);
    }
    res.status = e.status();
    res.effective_url = e.effective_url().unwrap_or_else(|| req.url.clone());
    if res.error.is_empty() && (res.status < 200 || res.status >= 400) {
        res.error = format!("HTTP {}", res.status);
    }
    res.body = body;
    res.headers = sink.headers;
    res.set_cookies = sink.set_cookies;
    res
}

pub fn get_text(url: &str, headers: &[(&str, &str)]) -> Response {
    let mut req = Request::get(url);
    for (k, v) in headers {
        req.headers.insert(k.to_string(), v.to_string());
    }
    fetch(&req)
}

struct Progress<'a> {
    f: &'a mut dyn FnMut(u64, u64) -> bool,
    offset: u64,
}

extern "C" fn xfer_info(p: *mut c_void, dltotal: i64, dlnow: i64, _: i64, _: i64) -> c_int {
    let ctx = unsafe { &mut *(p as *mut Progress) };
    if aborted() {
        return 1;
    }
    let total = if dltotal > 0 { ctx.offset + dltotal as u64 } else { 0 };
    if (ctx.f)(ctx.offset + dlnow.max(0) as u64, total) { 0 } else { 1 }
}

/// Downloads to `path` via a ".part" file, resuming an earlier partial file when the server
/// supports ranges. `progress(downloaded, total)` returns false to abort.
pub fn download_file(
    url: &str,
    headers: &Headers,
    http11: bool,
    path: &str,
    progress: &mut dyn FnMut(u64, u64) -> bool,
) -> Result<(), String> {
    let part = format!("{path}.part");
    let mut offset = host::stat(&part).map(|s| s.size.max(0) as u64).unwrap_or(0);
    for _ in 0..2 {
        let Some(file) = host::File::open(&part, if offset > 0 { "ab" } else { "wb" }) else {
            return Err(format!("cannot open {part}"));
        };
        let Some(mut e) = Easy::new(url, 0) else { return Err(String::from("curl init failed")) };
        e.set_long(CURLOPT_LOW_SPEED_LIMIT, 1);
        e.set_long(CURLOPT_LOW_SPEED_TIME, 30);
        if http11 {
            e.set_long(CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1);
        }
        e.set_headers(headers);
        if offset > 0 {
            unsafe { curl_easy_setopt(e.h, CURLOPT_RESUME_FROM_LARGE, offset as i64) };
        }
        e.set_ptr(CURLOPT_WRITEFUNCTION, write_file as WriteFn as *mut c_void);
        e.set_ptr(CURLOPT_WRITEDATA, file.raw());
        let mut ctx = Box::new(Progress { f: &mut *progress, offset });
        e.set_ptr(CURLOPT_XFERINFOFUNCTION, xfer_info as XferFn as *mut c_void);
        e.set_ptr(CURLOPT_XFERINFODATA, &mut *ctx as *mut Progress as *mut c_void);
        e.set_long(CURLOPT_NOPROGRESS, 0);
        let rc = e.perform();
        let status = e.status();
        drop(e);
        drop(ctx);
        let closed = file.close();

        if offset > 0 && (status == 200 || status == 416 || rc == CURLE_RANGE_ERROR) {
            // Server ignored or rejected the range: start over once.
            host::unlink(&part);
            offset = 0;
            continue;
        }
        if rc != CURLE_OK {
            return Err(strerror(rc));
        }
        if status >= 400 {
            host::unlink(&part); // the body is an error page, not image data
            return Err(format!("HTTP {status}"));
        }
        if !closed {
            return Err(format!("写入失败（{}）", host::strerror(host::errno())));
        }
        host::unlink(path);
        if !host::rename(&part, path) {
            return Err(String::from("rename failed"));
        }
        return Ok(());
    }
    Err(String::from("download failed"))
}

/// Resolves `rel` against `base` (RFC 3986); returns `rel` unchanged if it cannot be resolved.
pub fn url_resolve(base: &str, rel: &str) -> String {
    if rel.is_empty() {
        return String::from(base);
    }
    if rel.starts_with("//") {
        return match base.find("://") {
            Some(p) => format!("{}{}", &base[..p + 1], rel),
            None => format!("https:{rel}"),
        };
    }
    let mut out = String::from(rel);
    unsafe {
        let u = curl_url();
        let b = cstr(base);
        let r = cstr(rel);
        if curl_url_set(u, CURLUPART_URL, b.as_ptr() as _, 0) == CURLUE_OK
            && curl_url_set(u, CURLUPART_URL, r.as_ptr() as _, 0) == CURLUE_OK
        {
            let mut s: *mut c_char = ptr::null_mut();
            if curl_url_get(u, CURLUPART_URL, &mut s, 0) == CURLUE_OK {
                out = from_cstr(s);
                curl_free(s as *mut c_void);
            }
        }
        curl_url_cleanup(u);
    }
    out
}

/// Serialises headers as a JSON object (for the C ABI).
pub fn headers_from_json(v: &serde_json::Value) -> Headers {
    let mut h = Headers::new();
    if let Some(o) = v.as_object() {
        for (k, val) in o {
            if let Some(s) = val.as_str() {
                h.insert(k.clone(), String::from(s));
            }
        }
    }
    h
}

