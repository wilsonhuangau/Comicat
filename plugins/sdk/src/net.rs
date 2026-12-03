//! Readable errors and charset helpers for responses.

use crate::http::{Headers, Response};
use crate::{util, Result};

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

pub fn headers_of(pairs: &[(&str, &str)]) -> Headers {
    let mut h = Headers::new();
    for (k, v) in pairs {
        h.insert(String::from(*k), String::from(*v));
    }
    h
}

/// "[what] 解析失败 url=… 响应片段=…" with the first 300 characters of the body.
pub fn parse_error(what: &str, url: &str, body: &str) -> String {
    format!("[{what}] 解析失败 url={url} 响应片段={}", util::snippet(body, 300))
}

#[cfg(feature = "gb")]
pub fn decode_gb18030(b: &[u8]) -> String {
    encoding_rs::GB18030.decode_without_bom_handling(b).0.into_owned()
}

/// GBK percent-encoding of a query ("%D2%BB..."), as old ASP sites expect.
#[cfg(feature = "gb")]
pub fn gbk_percent(s: &str) -> String {
    let (bytes, _, _) = encoding_rs::GBK.encode(s);
    let mut out = String::new();
    for b in bytes.iter() {
        out.push_str(&format!("%{:02X}", b));
    }
    out
}

/// Text of a body: the charset of Content-Type when it names a GB one, else UTF-8, falling back
/// to GB18030 when the bytes are not valid UTF-8.
#[cfg(feature = "gb")]
pub fn decode_auto(res: &Response) -> String {
    let ct = res.header("content-type").unwrap_or("").to_ascii_lowercase();
    if let Some(p) = ct.find("charset=") {
        let cs = ct[p + 8..].trim().trim_matches('"');
        let cs = cs.split(';').next().unwrap_or("").trim();
        if matches!(cs, "gb2312" | "gbk" | "gb18030") {
            return decode_gb18030(&res.body);
        }
    }
    match std::str::from_utf8(&res.body) {
        Ok(s) => s.to_string(),
        Err(_) => decode_gb18030(&res.body),
    }
}
