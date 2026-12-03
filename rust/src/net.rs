//! The request layer every source goes through: per-host rate limit, per-source cookie jar,
//! charset decoding and readable errors.

use alloc::format;
use alloc::string::String;
use core::sync::atomic::{AtomicU32, Ordering};

use crate::cookies;
use crate::host;
use crate::http::{self, Request, Response};
use crate::model::Result;
use crate::ratelimit::{self, Rate};
use crate::storage;
use crate::util;

/// How a source wants its requests treated.
#[derive(Clone, Copy)]
pub struct Policy<'a> {
    pub source: &'a str,
    /// Rate limit for this request (the source decides per URL), if any.
    pub rate: Option<Rate>,
    /// Only keep Set-Cookie cookies with this name (some sites want exactly one session cookie back).
    pub only_cookie: Option<&'a str>,
}

pub fn send(p: &Policy, mut req: Request) -> Response {
    let host_key = util::url_host(&req.url);
    if let Some(rate) = p.rate {
        ratelimit::acquire(&host_key, rate);
    }
    let jar = cookies::header_for(p.source, &host_key);
    if !jar.is_empty() {
        let merged = match req.headers.get("Cookie") {
            Some(existing) if !existing.is_empty() => format!("{existing}; {jar}"),
            _ => jar,
        };
        req.headers.insert(String::from("Cookie"), merged);
    }
    let res = http::fetch(&req);
    cookies::store(p.source, &host_key, &res.set_cookies, p.only_cookie);
    dump(&req, &res);
    res
}

/// Fixture capture: with `YOMI_DUMP_DIR` set, every response is written there.
fn dump(req: &Request, res: &Response) {
    static N: AtomicU32 = AtomicU32::new(0);
    let Some(dir) = host::getenv("YOMI_DUMP_DIR") else { return };
    let _ = storage::make_dirs(&dir);
    let n = N.fetch_add(1, Ordering::SeqCst);
    let name: String = util::strip_origin(&req.url)
        .chars()
        .map(|c| if c.is_ascii_alphanumeric() || c == '.' || c == '-' { c } else { '_' })
        .take(80)
        .collect();
    let base = format!("{dir}/{n:03}_{}_{name}", req.method);
    storage::write_file(&format!("{base}.body"), &res.body);
    let mut head = format!("{} {}\nstatus {}\n", req.method, req.url, res.status);
    for (k, v) in &res.headers {
        head.push_str(&format!("{k}: {v}\n"));
    }
    if !req.body.is_empty() {
        head.push_str(&format!("\nbody: {}\n", String::from_utf8_lossy(&req.body)));
    }
    storage::write_file(&format!("{base}.head"), head.as_bytes());
}

/// Readable (Chinese) message for a failed response.
pub fn status_error(res: &Response, url: &str) -> String {
    if res.status == 0 {
        let why = if res.error.is_empty() { String::from("未知错误") } else { res.error.clone() };
        return format!("无法连接到源站：{why}（{url}）");
    }
    match res.status {
        500..=599 => format!("源站暂时无法访问 (HTTP {})", res.status),
        403 => format!("源站拒绝了请求 (HTTP 403)：{url}"),
        404 => format!("页面不存在 (HTTP 404)：{url}"),
        s => format!("请求失败 (HTTP {s})：{url}"),
    }
}

/// `Ok(res)` for 2xx, a readable error otherwise.
pub fn ok_or_err(res: Response, url: &str) -> Result<Response> {
    if res.status >= 200 && res.status < 300 && res.error.is_empty() {
        Ok(res)
    } else {
        Err(status_error(&res, url))
    }
}

/// "[what] 解析失败 url=… 响应片段=…" with the first 300 characters of the body.
pub fn parse_error(what: &str, url: &str, body: &str) -> String {
    format!("[{what}] 解析失败 url={url} 响应片段={}", util::snippet(body, 300))
}
