//! HTTP through the host (libcurl). Requests carry this source's cookie jar automatically and
//! keep the cookies a response sets.

use std::collections::BTreeMap;

use serde_json::{json, Value};

use crate::{abi, util, Rate};

pub type Headers = BTreeMap<String, String>;

#[derive(Clone, Debug)]
pub struct Request {
    pub method: String,
    pub url: String,
    pub headers: Headers,
    pub body: Vec<u8>,
    pub timeout_sec: i64,
    /// Force HTTP/1.1 (some WAFs only accept browser-shaped requests).
    pub http11: bool,
    /// Wait for this rate limit (per host) before sending.
    pub rate: Option<Rate>,
    /// Only keep Set-Cookie cookies with this name.
    pub only_cookie: Option<String>,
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
            rate: None,
            only_cookie: None,
        }
    }

    pub fn post_form(url: &str, form: &[(&str, &str)]) -> Self {
        let mut r = Request::get(url);
        r.method = String::from("POST");
        let body: Vec<String> = form.iter().map(|(k, v)| format!("{}={}", util::url_encode_component(k), util::url_encode_component(v))).collect();
        r.body = body.join("&").into_bytes();
        r.headers.insert(String::from("Content-Type"), String::from("application/x-www-form-urlencoded"));
        r
    }

    pub fn header(mut self, k: &str, v: &str) -> Self {
        self.headers.insert(k.into(), v.into());
        self
    }
}

#[derive(Clone, Debug, Default)]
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

pub fn send(req: Request) -> Response {
    let head = json!({
        "method": req.method,
        "url": req.url,
        "headers": req.headers,
        "timeout": req.timeout_sec,
        "http11": req.http11,
        "rate": req.rate,
        "only_cookie": req.only_cookie,
    });
    let (v, body) = abi::host("http", head, &req.body);
    let s = |k: &str| v.get(k).and_then(Value::as_str).unwrap_or("").to_string();
    let pairs = |k: &str| -> Vec<(String, String)> {
        v.get(k)
            .and_then(Value::as_array)
            .map(|a| a.iter().filter_map(|p| Some((p.get(0)?.as_str()?.to_string(), p.get(1)?.as_str()?.to_string()))).collect())
            .unwrap_or_default()
    };
    let mut res = Response {
        status: v.get("status").and_then(Value::as_i64).unwrap_or(0),
        body,
        effective_url: s("url"),
        error: s("error"),
        headers: pairs("headers"),
        set_cookies: v
            .get("set_cookies")
            .and_then(Value::as_array)
            .map(|a| a.iter().filter_map(|x| x.as_str().map(String::from)).collect())
            .unwrap_or_default(),
    };
    if res.effective_url.is_empty() {
        res.effective_url = req.url;
    }
    res
}

/// Resolves `rel` against `base` (RFC 3986, by the host); returns `rel` if it cannot be resolved.
pub fn url_resolve(base: &str, rel: &str) -> String {
    let (v, _) = abi::host("url_resolve", json!({ "base": base, "rel": rel }), &[]);
    v.get("url").and_then(Value::as_str).map(String::from).unwrap_or_else(|| rel.to_string())
}
