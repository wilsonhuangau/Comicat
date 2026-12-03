//! Image cache: `<data>/cache/img/<fnv64(url)>.<ext>`, written through `.part` and renamed.
//! LRU eviction by mtime above a size limit, checked at startup and every 50 writes. Covers and
//! chapter pages share it; covers of favourites and downloads are never evicted (`offline`).

use alloc::collections::BTreeSet;
use alloc::format;
use alloc::string::String;
use alloc::sync::Arc;
use alloc::vec::Vec;
use core::sync::atomic::{AtomicBool, AtomicU32, AtomicU64, Ordering};

use crate::cookies;
use crate::host;
use crate::http;
use crate::model::Result;

use crate::ratelimit;
use crate::source::{self, Source};
use crate::storage;
use crate::sync::Mutex;
use crate::util;

const DEFAULT_LIMIT: u64 = 300 * 1024 * 1024;
const CHECK_EVERY: u32 = 50;

static LIMIT: AtomicU64 = AtomicU64::new(DEFAULT_LIMIT);
static WRITES: AtomicU32 = AtomicU32::new(0);
static INFLIGHT: Mutex<BTreeSet<String>> = Mutex::new(BTreeSet::new());

#[allow(dead_code)]
pub fn set_limit(bytes: u64) {
    LIMIT.store(bytes, Ordering::SeqCst);
}

pub fn dir() -> String {
    storage::data_path("cache/img")
}

pub fn ext_for(url: &str) -> String {
    let e = util::ext_of(url, "").to_ascii_lowercase();
    if matches!(e.as_str(), ".jpg" | ".jpeg" | ".png" | ".gif" | ".webp" | ".avif" | ".bmp") { e } else { String::from(".img") }
}

pub fn path_for(url: &str) -> String {
    format!("{}/{}{}", dir(), util::fnv1a(url), ext_for(url))
}

/// "file:///x/y.jpg" -> "/x/y.jpg"; other URLs None.
pub fn local_path(url: &str) -> Option<String> {
    url.strip_prefix("file://").map(String::from)
}

/// First bytes of a file.
fn head_of(path: &str) -> Vec<u8> {
    let mut buf = [0u8; 16];
    let n = host::File::open(path, "rb").map(|mut f| f.read(&mut buf)).unwrap_or(0);
    buf[..n].to_vec()
}

/// Downloads `url` to `dest` with the source's image headers, cookies and rate limit. A reply
/// that is plainly not an image (an HTML/JSON error page) is an error.
pub fn download_to(src: &dyn Source, url: &str, dest: &str, cancel: &Arc<AtomicBool>) -> Result<()> {
    let mut headers = http::Headers::new();
    for (k, v) in src.image_headers(url) {
        headers.insert(k, v);
    }
    let host_key = util::url_host(url);
    let jar = cookies::header_for(src.id(), &host_key);
    if !jar.is_empty() {
        headers.insert(String::from("Cookie"), jar);
    }
    if let Some(r) = src.image_rate(url) {
        ratelimit::acquire(&host_key, r);
    }
    let c = cancel.clone();
    let mut progress = move |_done: u64, _total: u64| !c.load(Ordering::SeqCst);
    http::download_file(url, &headers, src.force_http11(), dest, &mut progress).map_err(|e| {
        if cancel.load(Ordering::SeqCst) {
            String::from("已取消")
        } else if let Some(code) = e.strip_prefix("HTTP ") {
            match code.trim().parse::<i64>() {
                Ok(c) if c >= 500 => format!("图片服务器暂时无法访问 (HTTP {c})：{url}"),
                Ok(c) => format!("图片下载失败 (HTTP {c})：{url}"),
                Err(_) => format!("图片下载失败：{e}：{url}"),
            }
        } else {
            format!("图片下载失败：{e}：{url}")
        }
    })?;
    let head = head_of(dest);
    if matches!(head.first(), Some(b'<') | Some(b'{')) {
        host::unlink(dest);
        return Err(format!("图片地址返回的不是图片（可能被源站拦截）：{url}"));
    }
    Ok(())
}

/// The cached file of `url`, downloading it first when needed. `file://` URLs return their
/// local path at once.
pub fn image(source_id: &str, url: &str, cancel: &Arc<AtomicBool>) -> Result<String> {
    if let Some(p) = local_path(url) {
        return Ok(p);
    }
    let path = path_for(url);
    loop {
        if let Some(st) = host::stat(&path) {
            if st.size > 0 {
                // Mark as used (best effort), but not on every hit.
                if host::unix_secs() - st.mtime > 60 {
                    host::utime(&path, host::unix_secs());
                }
                return Ok(path);
            }
        }
        // One download per URL at a time: a second request for the same cover waits for it.
        if INFLIGHT.lock().insert(path.clone()) {
            break;
        }
        if cancel.load(Ordering::SeqCst) {
            return Err(String::from("已取消"));
        }
        host::sleep_ms(40);
    }
    let result = fill(source_id, url, &path, cancel);
    INFLIGHT.lock().remove(&path);
    result.map(|_| path)
}

fn fill(source_id: &str, url: &str, path: &str, cancel: &Arc<AtomicBool>) -> Result<()> {
    let Some(src) = source::get(source_id) else { return Err(format!("未知的源：{source_id}")) };
    let _ = storage::make_dirs(&dir());
    download_to(src.as_ref(), url, path, cancel)?;
    if WRITES.fetch_add(1, Ordering::SeqCst) % CHECK_EVERY == CHECK_EVERY - 1 {
        evict();
    }
    Ok(())
}

/// (path, size, mtime) of every finished file.
fn entries() -> Vec<(String, i64, i64)> {
    let d = dir();
    let mut v = Vec::new();
    for (name, is_dir) in host::list_dir(&d).unwrap_or_default() {
        if is_dir || name.ends_with(".part") || name.ends_with(".tmp") {
            continue;
        }
        let p = format!("{d}/{name}");
        if let Some(st) = host::stat(&p) {
            v.push((p, st.size, st.mtime));
        }
    }
    v
}

pub fn size() -> u64 {
    entries().iter().map(|e| e.1.max(0) as u64).sum()
}

/// Deletes the least recently used files until the cache is under 80% of the limit.
/// Returns the bytes freed.
pub fn evict() -> u64 {
    let limit = LIMIT.load(Ordering::SeqCst);
    let mut e = entries();
    let mut total: u64 = e.iter().map(|x| x.1.max(0) as u64).sum();
    if total <= limit {
        return 0;
    }
    e.sort_by_key(|x| x.2);
    let target = limit / 10 * 8;
    let mut freed = 0;
    let keep = crate::offline::pinned();
    for (p, size, _) in e {
        if total <= target {
            break;
        }
        if keep.contains(&p) {
            continue; // covers of favourites and downloads stay for offline use
        }
        if host::unlink(&p) {
            total = total.saturating_sub(size.max(0) as u64);
            freed += size.max(0) as u64;
        }
    }
    freed
}

/// Removes every cached image except the covers of favourites and downloads; returns the
/// bytes freed.
pub fn clear() -> u64 {
    let mut freed = 0;
    let keep = crate::offline::pinned();
    for (p, size, _) in entries() {
        if keep.contains(&p) {
            continue;
        }
        if host::unlink(&p) {
            freed += size.max(0) as u64;
        }
    }
    freed
}
