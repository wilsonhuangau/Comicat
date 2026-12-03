//! The C ABI (`include/yomi_core.h`): JSON commands in, `{"ok":..}` JSON out.
//!
//! `yomi_request` runs a command on a core pool and returns an id to poll; `yomi_call` runs the
//! cheap local commands synchronously. Every returned `char*` is malloc'd and released with
//! `yomi_free`.

use alloc::boxed::Box;
use alloc::collections::BTreeMap;
use alloc::format;
use alloc::string::{String, ToString};
use alloc::sync::Arc;
use alloc::vec::Vec;
use core::ffi::{c_char, c_void};
use core::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use serde_json::{json, Value};

use crate::host::{self, from_cstr};
use crate::model::{FilterState, Result};
use crate::source::{self, Source};
use crate::stores::{self, HistoryEntry, LibraryEntry};
use crate::sync::Mutex;
use crate::{cache, cookies, downloads, http, offline, plugin, pool, storage};

extern "C" {
    fn free(p: *mut c_void);
    fn xmlInitParser();
}

// ---------- strings -------------------------------------------------------------------------

fn ret(mut v: Vec<u8>) -> *mut c_char {
    v.push(0);
    let p = v.as_mut_ptr();
    core::mem::forget(v);
    p as *mut c_char
}

fn envelope(r: Result<Value>) -> String {
    match r {
        Ok(d) => json!({ "ok": true, "data": d }).to_string(),
        Err(e) => json!({ "ok": false, "error": e }).to_string(),
    }
}

#[no_mangle]
pub extern "C" fn yomi_free(p: *mut c_char) {
    if !p.is_null() {
        unsafe { free(p as *mut c_void) }
    }
}

// ---------- init ----------------------------------------------------------------------------

#[no_mangle]
pub unsafe extern "C" fn yomi_init(data_dir: *const c_char, cacert_path: *const c_char) {
    let dir = from_cstr(data_dir);
    let ca = from_cstr(cacert_path);
    init(&dir, if ca.is_empty() { None } else { Some(&ca) });
}

/// How long after start the housekeeping jobs wait. Run at once, they stat every file in
/// cache/img (1000+ on a used console) and refresh every favourite through the source plugins
/// while borealis creates the window and reads romfs from the same SD card: the window took
/// 2.2 s to appear instead of ~0.1 s (Comicat log, 2026-12-03).
const HOUSEKEEPING_DELAY_MS: u32 = if cfg!(test) { 0 } else { 8000 };

pub fn init(data_dir: &str, cacert: Option<&str>) {
    if !data_dir.is_empty() {
        storage::set_data_root(data_dir);
    }
    stores::reset();
    cookies::reset();
    plugin::reset();
    downloads::reset();
    http::set_cacert(cacert);
    unsafe { xmlInitParser() };
    http::global_init();
    let _ = storage::make_dirs(&storage::data_path("cache/img"));
    plugin::load_all();
    downloads::init();
    pool::general(|| {
        host::sleep_ms(HOUSEKEEPING_DELAY_MS);
        cache::evict();
        offline::keep_library();
    });
}

// ---------- request registry ----------------------------------------------------------------

struct Slot {
    result: Option<String>,
    cancel: Arc<AtomicBool>,
}

static REQS: Mutex<BTreeMap<u64, Slot>> = Mutex::new(BTreeMap::new());
static NEXT_ID: AtomicU64 = AtomicU64::new(1);

fn parse(p: *const c_char) -> Result<Value> {
    let s = unsafe { from_cstr(p) };
    serde_json::from_str(&s).map_err(|e| format!("命令不是有效的 JSON：{e}"))
}

#[no_mangle]
pub unsafe extern "C" fn yomi_request(json_cmd: *const c_char) -> u64 {
    request(parse(json_cmd))
}

pub fn request(cmd: Result<Value>) -> u64 {
    let id = NEXT_ID.fetch_add(1, Ordering::SeqCst);
    let cancel = Arc::new(AtomicBool::new(false));
    REQS.lock().insert(id, Slot { result: None, cancel: cancel.clone() });
    let cmd = match cmd {
        Ok(c) => c,
        Err(e) => {
            finish(id, Err(e));
            return id;
        }
    };
    let name = cmd.get("cmd").and_then(Value::as_str).unwrap_or("").to_string();
    let is_image = name == "image";
    let job = move || {
        let r = exec_async(&name, &cmd, &cancel);
        finish(id, r);
    };
    if is_image { pool::image(job) } else { pool::general(job) }
    id
}

fn finish(id: u64, r: Result<Value>) {
    let text = envelope(r);
    if let Some(slot) = REQS.lock().get_mut(&id) {
        slot.result = Some(text);
    } // cancelled: the result is dropped
}

#[no_mangle]
pub extern "C" fn yomi_poll(id: u64) -> *mut c_char {
    match poll(id) {
        Some(s) => ret(s.into_bytes()),
        None => core::ptr::null_mut(),
    }
}

pub fn poll(id: u64) -> Option<String> {
    let mut m = REQS.lock();
    match m.get(&id) {
        None => Some(envelope(Err(String::from("请求不存在或已被取消")))),
        Some(s) if s.result.is_none() => None,
        Some(_) => m.remove(&id).and_then(|s| s.result),
    }
}

/// Quitting: aborts all HTTP transfers and waits (up to `timeout_ms`) until none is running.
/// False if some were still running at the timeout.
#[no_mangle]
pub extern "C" fn yomi_http_shutdown(timeout_ms: u32) -> bool {
    crate::http::shutdown(timeout_ms)
}

#[no_mangle]
pub extern "C" fn yomi_cancel(id: u64) {
    cancel(id)
}

pub fn cancel(id: u64) {
    if let Some(slot) = REQS.lock().remove(&id) {
        slot.cancel.store(true, Ordering::SeqCst);
    }
}

#[no_mangle]
pub unsafe extern "C" fn yomi_call(json_cmd: *const c_char) -> *mut c_char {
    ret(call(parse(json_cmd)).into_bytes())
}

pub fn call(cmd: Result<Value>) -> String {
    envelope(cmd.and_then(|c| exec_sync(&c)))
}

// ---------- argument helpers ----------------------------------------------------------------

fn s<'a>(v: &'a Value, k: &str) -> &'a str {
    v.get(k).and_then(Value::as_str).unwrap_or("")
}

fn need<'a>(v: &'a Value, k: &str) -> Result<&'a str> {
    let x = s(v, k);
    if x.is_empty() { Err(format!("缺少参数 {k}")) } else { Ok(x) }
}

fn page_of(v: &Value) -> u32 {
    v.get("page").and_then(Value::as_u64).unwrap_or(1).max(1) as u32
}

fn source_of(v: &Value) -> Result<Box<dyn Source>> {
    let id = need(v, "source")?;
    source::get(id).ok_or_else(|| format!("未知的源：{id}"))
}

fn to_json<T: serde::Serialize>(t: &T) -> Result<Value> {
    serde_json::to_value(t).map_err(|e| format!("内部错误：{e}"))
}

fn filters_of(v: &Value) -> FilterState {
    let mut f = FilterState::new();
    if let Some(o) = v.get("filters").and_then(Value::as_object) {
        for (k, val) in o {
            match val {
                Value::String(x) => {
                    f.insert(k.clone(), x.clone());
                }
                Value::Number(n) => {
                    f.insert(k.clone(), n.to_string());
                }
                _ => {}
            }
        }
    }
    f
}

fn sources_enabled() -> Vec<Box<dyn Source>> {
    let st = stores::settings();
    source::all().into_iter().filter(|s| !st.disabled_sources.iter().any(|e| e == s.id())).collect()
}

// ---------- async commands ------------------------------------------------------------------

fn exec_async(name: &str, v: &Value, cancel: &Arc<AtomicBool>) -> Result<Value> {
    match name {
        "popular" => to_json(&source_of(v)?.popular(page_of(v))?),
        "latest" => to_json(&source_of(v)?.latest(page_of(v))?),
        "search" => {
            let q = s(v, "query");
            to_json(&source_of(v)?.search(page_of(v), q, &filters_of(v))?)
        }
        "search_all" => search_all(need(v, "query")?, cancel),
        "plugin_available" => plugin::available(),
        "plugin_install" => to_json(&plugin::install(need(v, "id")?)?),
        "details" => details(v),
        "pages" => {
            let src = source_of(v)?;
            let url = need(v, "chapter_url")?;
            if let Some(p) = downloads::offline_pages(src.id(), url) {
                return Ok(json!({ "pages": p, "offline": true }));
            }
            Ok(json!({ "pages": src.pages(url)?, "offline": false }))
        }
        "image" => {
            let src = need(v, "source")?;
            let url = need(v, "url")?;
            Ok(json!({ "path": cache::image(src, url, cancel)? }))
        }
        "library_refresh" => library_refresh(cancel),
        "download_enqueue" => {
            let src = source_of(v)?;
            let m = v.get("manga").unwrap_or(&Value::Null);
            let chapters: Vec<downloads::Chap> = v
                .get("chapters")
                .and_then(Value::as_array)
                .map(|a| a.iter().map(|c| downloads::Chap { url: String::from(s(c, "url")), name: String::from(s(c, "name")) }).collect())
                .unwrap_or_default();
            let chapters: Vec<downloads::Chap> = chapters.into_iter().filter(|c| !c.url.is_empty()).collect();
            if chapters.is_empty() {
                return Err(String::from("没有要下载的章节"));
            }
            let n = downloads::enqueue(src.id(), need(m, "url")?, s(m, "title"), s(m, "cover"), &chapters);
            Ok(json!({ "queued": n }))
        }
        _ => exec_sync(v),
    }
}

fn details(v: &Value) -> Result<Value> {
    let src = source_of(v)?;
    let url = need(v, "url")?;
    // Without network the saved copy (or the downloads) stands in, so favourites and
    // downloaded chapters still open.
    let (mut d, chapters, offline_error) = match src.details(url) {
        Ok((d, c)) => (d, c, None),
        Err(e) => match offline::load(src.id(), url) {
            Some((d, c)) => (d, c, Some(e)),
            None => return Err(e),
        },
    };
    // The UI keys read marks, history and the library by the URL it asked with.
    d.url = String::from(url);
    d.source = String::from(src.id());
    if offline_error.is_none() {
        stores::library_set_chapter_count(src.id(), url, chapters.len() as u32);
        offline::save(src.id(), url, &d, &chapters);
    }
    let mut out = json!({
        "details": d,
        "chapters": chapters,
        "read": stores::read_list(src.id(), url),
        "downloaded": downloads::downloaded_urls(src.id(), url),
    });
    if let Some(h) = stores::history_get(src.id(), url) {
        out["history"] = to_json(&h)?;
    }
    if let Some(e) = offline_error {
        out["offline"] = json!(true);
        out["offline_error"] = json!(e);
    }
    Ok(out)
}

/// Searches every enabled source in parallel; one failing source does not fail the rest.
fn search_all(query: &str, cancel: &Arc<AtomicBool>) -> Result<Value> {
    let srcs = sources_enabled();
    let n = srcs.len();
    let results: Arc<Mutex<Vec<Option<Value>>>> = Arc::new(Mutex::new((0..n).map(|_| None).collect()));
    for (i, src) in srcs.into_iter().enumerate() {
        let results = results.clone();
        let q = String::from(query);
        pool::search(move || {
            let r = src.search(1, &q, &FilterState::new());
            let entry = match r {
                Ok(p) => json!({ "source": src.id(), "name": src.name(), "ok": true, "items": p.items }),
                Err(e) => json!({ "source": src.id(), "name": src.name(), "ok": false, "error": e, "items": [] }),
            };
            results.lock()[i] = Some(entry);
        });
    }
    loop {
        if cancel.load(Ordering::SeqCst) {
            return Err(String::from("已取消"));
        }
        if results.lock().iter().all(Option::is_some) {
            break;
        }
        host::sleep_ms(20);
    }
    let out: Vec<Value> = results.lock().iter().map(|e| e.clone().unwrap_or(Value::Null)).collect();
    Ok(Value::Array(out))
}

/// Fetches the chapter list of every favourite, one by one (the sources rate limit
/// themselves), and reports `unwatched` per entry (see `unwatched`).
fn library_refresh(cancel: &Arc<AtomicBool>) -> Result<Value> {
    let st = stores::settings();
    let mut out = Vec::new();
    for e in stores::library_list() {
        if cancel.load(Ordering::SeqCst) {
            return Err(String::from("已取消"));
        }
        let Some(src) = source::get(&e.source) else { continue };
        match src.details(&e.url) {
            Ok((mut d, chapters)) => {
                d.url = e.url.clone();
                d.source = e.source.clone();
                offline::save(&e.source, &e.url, &d, &chapters);
                stores::library_set_chapter_count(&e.source, &e.url, chapters.len() as u32);
                out.push(json!({ "source": e.source, "url": e.url, "unwatched": unwatched(&e.source, &e.url) }));
            }
            Err(err) => out.push(json!({ "source": e.source, "url": e.url, "unwatched": unwatched(&e.source, &e.url), "error": err })),
        }
    }
    Ok(Value::Array(out))
}

/// The 书架 mark of a favourite: how many chapters of the same group are newer than the one in
/// its history (from the saved chapter list). 0 without history.
pub fn unwatched(source: &str, url: &str) -> u32 {
    let Some(h) = stores::history_get(source, url) else { return 0 };
    let Some((_, chapters)) = offline::load(source, url) else { return 0 };
    // Chapters are newest first.
    let Some(pos) = chapters.iter().position(|c| c.url == h.chapter_url) else { return 0 };
    let group = &chapters[pos].group;
    chapters[..pos].iter().filter(|c| c.group == *group).count() as u32
}

/// Favourites with unread chapters after the last read one: `[{source, url, unwatched}]`.
fn library_updates() -> Value {
    let list: Vec<Value> = stores::library_list()
        .into_iter()
        .filter_map(|e| {
            let n = unwatched(&e.source, &e.url);
            (n > 0).then(|| json!({ "source": e.source, "url": e.url, "unwatched": n }))
        })
        .collect();
    Value::Array(list)
}

// ---------- sync commands -------------------------------------------------------------------

/// The object holding the fields: `key` when present, else the command itself.
fn body<'a>(v: &'a Value, key: &str) -> &'a Value {
    match v.get(key) {
        Some(x) if x.is_object() => x,
        _ => v,
    }
}

fn exec_sync(v: &Value) -> Result<Value> {
    let name = s(v, "cmd");
    match name {
        "sources" => {
            let st = stores::settings();
            let list: Vec<Value> = source::all()
                .into_iter()
                .map(|x| {
                    json!({
                        "id": x.id(), "name": x.name(),
                        "enabled": !st.disabled_sources.iter().any(|e| e == x.id()),
                        "filters": x.filters(),
                    })
                })
                .collect();
            Ok(Value::Array(list))
        }
        "plugin_installed" => Ok(plugin::installed_json()),
        "plugin_reload" => {
            plugin::load_all();
            Ok(plugin::installed_json())
        }
        "plugin_repo" => Ok(json!({ "url": plugin::repo() })),
        "plugin_repo_set" => {
            plugin::set_repo(s(v, "url"));
            Ok(json!({ "url": plugin::repo() }))
        }
        "plugin_uninstall" => {
            plugin::uninstall(need(v, "id")?)?;
            Ok(plugin::installed_json())
        }
        "plugin_settings" => plugin::settings_json(need(v, "id")?),
        "plugin_setting_set" => {
            plugin::set_setting(need(v, "id")?, need(v, "key")?, s(v, "value"));
            plugin::settings_json(need(v, "id")?)
        }
        "library_list" => to_json(&stores::library_list()),
        "library_updates" => Ok(library_updates()),
        "library_add" => {
            let m = body(v, "manga");
            let e = LibraryEntry {
                source: String::from(need(m, "source")?),
                url: String::from(need(m, "url")?),
                title: String::from(s(m, "title")),
                cover: String::from(s(m, "cover")),
                added_at: m.get("added_at").and_then(Value::as_i64).unwrap_or(0),
                last_chapter_count: m.get("last_chapter_count").and_then(Value::as_u64).unwrap_or(0) as u32,
            };
            offline::keep(&e.source, &e.url, &e.cover);
            to_json(&stores::library_add(e))
        }
        "library_remove" => to_json(&stores::library_remove(need(v, "source")?, need(v, "url")?)),
        "library_contains" => Ok(Value::Bool(stores::library_contains(need(v, "source")?, need(v, "url")?))),
        "history_list" => to_json(&stores::history_list()),
        "history_save" => {
            let m = body(v, "entry");
            let e = HistoryEntry {
                source: String::from(need(m, "source")?),
                url: String::from(need(m, "url")?),
                title: String::from(s(m, "title")),
                cover: String::from(s(m, "cover")),
                chapter_url: String::from(s(m, "chapter_url")),
                chapter_name: String::from(s(m, "chapter_name")),
                page: m.get("page").and_then(Value::as_u64).unwrap_or(0) as u32,
                updated_at: m.get("updated_at").and_then(Value::as_i64).unwrap_or(0),
            };
            to_json(&stores::history_save(e))
        }
        "history_remove" => {
            let m = body(v, "entry");
            to_json(&stores::history_remove(need(m, "source")?, need(m, "url")?))
        }
        "mark_read" => {
            let urls: Vec<String> = v
                .get("chapter_urls")
                .and_then(Value::as_array)
                .map(|a| a.iter().filter_map(|x| x.as_str().map(String::from)).collect())
                .unwrap_or_default();
            let read = v.get("read").and_then(Value::as_bool).unwrap_or(true);
            stores::mark_read(need(v, "source")?, need(v, "manga_url")?, &urls, read);
            Ok(Value::Null)
        }
        "settings_get" => Ok(stores::settings_json()),
        "settings_set" => {
            let patch = body(v, "settings");
            let st = stores::settings_set(patch)?;
            to_json(&st)
        }
        "download_list" => {
            let list: Vec<Value> = downloads::list()
                .into_iter()
                .map(|r| {
                    let mut o = json!({
                        "id": r.id, "source": r.source, "manga_title": r.manga_title, "chapter_name": r.chapter_name,
                        "state": r.state, "done": r.done, "total": r.total,
                        "manga_url": r.manga_url, "chapter_url": r.chapter_url, "manga_cover": r.manga_cover,
                    });
                    if let Some(e) = r.error {
                        o["error"] = Value::String(e);
                    }
                    o
                })
                .collect();
            Ok(Value::Array(list))
        }
        "download_pause" => {
            downloads::pause(need(v, "id")?);
            Ok(Value::Null)
        }
        "download_resume" => {
            downloads::resume(need(v, "id")?);
            Ok(Value::Null)
        }
        "download_delete" => {
            downloads::delete(need(v, "id")?);
            Ok(Value::Null)
        }
        "download_delete_manga" => {
            let n = downloads::delete_manga(need(v, "source")?, need(v, "manga_url")?);
            Ok(json!({ "deleted": n }))
        }
        "cache_clear" => Ok(json!({ "freed_bytes": cache::clear() })),
        "cache_size" => Ok(json!({ "bytes": cache::size() })),
        "version" => Ok(json!({ "core": env!("CARGO_PKG_VERSION") })),
        "" => Err(String::from("缺少参数 cmd")),
        other => Err(format!("未知命令：{other}")),
    }
}
