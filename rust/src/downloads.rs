//! Chapter download queue: 2 chapters at a time, 3 images per chapter, resumable.
//!
//! Layout: `<data>/downloads/<source>/<fnv(manga_url)>/<fnv(chapter_url)>/NNNN.<ext>` plus
//! `meta.json` (manga and chapter info, the page URLs, the page count). The queue lives in
//! `downloads.json`; after a restart everything that was queued or running continues, and
//! images already on disk (or half-written `.part` files) are not fetched again.

use alloc::collections::{BTreeMap, BTreeSet};
use alloc::format;
use alloc::string::{String, ToString};
use alloc::sync::Arc;
use alloc::vec::Vec;
use core::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};

use crate::cache;
use crate::host;
use crate::model::PageImage;
use crate::pool;
use crate::source::{self, Source};
use crate::storage;
use crate::sync::Mutex;
use crate::util;

/// Images of a chapter fetched at once: the 下载线程数 setting (1–8).
fn chapter_threads() -> usize {
    crate::stores::settings().download_threads.clamp(1, 8) as usize
}
/// Source plugins run on these threads inside the wasm interpreter, which needs more stack
/// than plain Rust code (256 KB was enough in release, with no margin).
const STACK: usize = 512 * 1024;

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct Record {
    pub id: String,
    pub source: String,
    pub manga_url: String,
    pub manga_title: String,
    pub manga_cover: String,
    pub chapter_url: String,
    pub chapter_name: String,
    /// queued | running | paused | done | error
    pub state: String,
    pub done: u32,
    pub total: u32,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub error: Option<String>,
}

struct State {
    loaded: bool,
    records: Vec<Record>,
    /// ids waiting in the pool queue
    scheduled: BTreeSet<String>,
    /// stop flags of the jobs that are running (or still shutting down)
    active: BTreeMap<String, Arc<AtomicBool>>,
}

static STATE: Mutex<State> =
    Mutex::new(State { loaded: false, records: Vec::new(), scheduled: BTreeSet::new(), active: BTreeMap::new() });

fn file() -> String {
    storage::data_path("downloads.json")
}

fn ensure(s: &mut State) {
    if !s.loaded {
        s.loaded = true;
        if let Some(t) = storage::read_string(&file()) {
            s.records = serde_json::from_str(&t).unwrap_or_default();
        }
    }
}

fn save(s: &State) {
    if let Ok(t) = serde_json::to_string(&s.records) {
        storage::write_file(&file(), t.as_bytes());
    }
}

pub fn reset() {
    let mut s = STATE.lock();
    s.loaded = false;
    s.records.clear();
    s.scheduled.clear();
    s.active.clear();
}

pub fn chapter_dir(source: &str, manga_url: &str, chapter_url: &str) -> String {
    storage::data_path(&format!("downloads/{source}/{}/{}", util::fnv1a(manga_url), util::fnv1a(chapter_url)))
}

fn record_id(source: &str, chapter_url: &str) -> String {
    util::fnv1a(&format!("{source}|{chapter_url}"))
}

fn dir_of(r: &Record) -> String {
    chapter_dir(&r.source, &r.manga_url, &r.chapter_url)
}

/// Resumes everything that was queued or running when the app last quit.
pub fn init() {
    let mut s = STATE.lock();
    ensure(&mut s);
    let mut ids = Vec::new();
    for r in s.records.iter_mut() {
        if r.state == "running" {
            r.state = String::from("queued");
        }
        if r.state == "queued" {
            ids.push(r.id.clone());
        }
    }
    save(&s);
    drop(s);
    for id in ids {
        schedule(&id);
    }
}

fn schedule(id: &str) {
    {
        let mut s = STATE.lock();
        if !s.scheduled.insert(String::from(id)) {
            return;
        }
    }
    let id = String::from(id);
    pool::download(move || run(&id));
}

pub struct Chap {
    pub url: String,
    pub name: String,
}

/// Queues chapters; returns how many were (re)queued. Finished ones are skipped.
pub fn enqueue(source: &str, manga_url: &str, manga_title: &str, manga_cover: &str, chapters: &[Chap]) -> usize {
    let mut ids = Vec::new();
    {
        let mut s = STATE.lock();
        ensure(&mut s);
        for c in chapters {
            let id = record_id(source, &c.url);
            if let Some(r) = s.records.iter_mut().find(|r| r.id == id) {
                if r.state == "done" || r.state == "queued" || r.state == "running" {
                    continue;
                }
                r.state = String::from("queued");
                r.error = None;
            } else {
                s.records.push(Record {
                    id: id.clone(),
                    source: String::from(source),
                    manga_url: String::from(manga_url),
                    manga_title: String::from(manga_title),
                    manga_cover: String::from(manga_cover),
                    chapter_url: c.url.clone(),
                    chapter_name: c.name.clone(),
                    state: String::from("queued"),
                    done: 0,
                    total: 0,
                    error: None,
                });
            }
            ids.push(id);
        }
        save(&s);
    }
    let n = ids.len();
    for id in ids {
        schedule(&id);
    }
    n
}

pub fn list() -> Vec<Record> {
    let mut s = STATE.lock();
    ensure(&mut s);
    s.records.clone()
}

pub fn pause(id: &str) {
    let mut s = STATE.lock();
    ensure(&mut s);
    if let Some(r) = s.records.iter_mut().find(|r| r.id == id) {
        if r.state == "queued" || r.state == "running" {
            r.state = String::from("paused");
        }
    }
    if let Some(f) = s.active.get(id) {
        f.store(true, Ordering::SeqCst);
    }
    save(&s);
}

pub fn resume(id: &str) {
    let mut ok = false;
    {
        let mut s = STATE.lock();
        ensure(&mut s);
        if let Some(r) = s.records.iter_mut().find(|r| r.id == id) {
            if r.state == "paused" || r.state == "error" {
                r.state = String::from("queued");
                r.error = None;
                ok = true;
            }
        }
        save(&s);
    }
    if ok {
        schedule(id);
    }
}

/// Removes the record and the downloaded files.
pub fn delete(id: &str) {
    let rec;
    {
        let mut s = STATE.lock();
        ensure(&mut s);
        if let Some(f) = s.active.get(id) {
            f.store(true, Ordering::SeqCst);
        }
        rec = s.records.iter().find(|r| r.id == id).cloned();
        s.records.retain(|r| r.id != id);
        save(&s);
    }
    if let Some(r) = rec {
        // A running job may still be writing; give it a moment to see the stop flag.
        for _ in 0..50 {
            if !STATE.lock().active.contains_key(id) {
                break;
            }
            host::sleep_ms(100);
        }
        storage::remove_tree(&dir_of(&r));
        host::rmdir(&storage::data_path(&format!("downloads/{}/{}", r.source, util::fnv1a(&r.manga_url))));
    }
}

/// Removes every record of one manga in any state, and its folder. Queued records just vanish
/// (their pool job finds no record and returns); running ones get their stop flag set and are
/// waited for before the files go. Returns how many records were removed.
pub fn delete_manga(source: &str, manga_url: &str) -> usize {
    let mut ids = Vec::new();
    {
        let mut s = STATE.lock();
        ensure(&mut s);
        for r in s.records.iter().filter(|r| r.source == source && r.manga_url == manga_url) {
            ids.push(r.id.clone());
        }
        for id in &ids {
            if let Some(f) = s.active.get(id) {
                f.store(true, Ordering::SeqCst);
            }
        }
        s.records.retain(|r| !(r.source == source && r.manga_url == manga_url));
        save(&s);
    }
    // Running jobs may still be writing; give them a moment to see the stop flag.
    for _ in 0..100 {
        let s = STATE.lock();
        if !ids.iter().any(|id| s.active.contains_key(id)) {
            break;
        }
        drop(s);
        host::sleep_ms(100);
    }
    let dir = storage::data_path(&format!("downloads/{source}/{}", util::fnv1a(manga_url)));
    storage::remove_tree(&dir);
    ids.len()
}

/// Chapter URLs of `manga_url` that are fully downloaded.
pub fn downloaded_urls(source: &str, manga_url: &str) -> Vec<String> {
    let mut s = STATE.lock();
    ensure(&mut s);
    s.records.iter().filter(|r| r.source == source && r.manga_url == manga_url && r.state == "done").map(|r| r.chapter_url.clone()).collect()
}

fn page_prefix(i: usize) -> String {
    format!("{:04}.", i + 1)
}

/// `file://` pages of a finished download, or None (then the caller goes online).
pub fn offline_pages(source: &str, chapter_url: &str) -> Option<Vec<PageImage>> {
    let rec = {
        let mut s = STATE.lock();
        ensure(&mut s);
        s.records.iter().find(|r| r.source == source && r.chapter_url == chapter_url && r.state == "done").cloned()?
    };
    let dir = dir_of(&rec);
    let mut names: Vec<String> = host::list_dir(&dir)?
        .into_iter()
        .filter(|(n, d)| !d && !n.ends_with(".part") && !n.ends_with(".tmp") && n.as_str() != "meta.json")
        .map(|(n, _)| n)
        .collect();
    names.sort();
    if names.is_empty() || (rec.total > 0 && names.len() != rec.total as usize) {
        return None;
    }
    Some(names.into_iter().enumerate().map(|(i, n)| PageImage { index: i as u32, url: format!("file://{dir}/{n}") }).collect())
}

fn write_meta(r: &Record, urls: &[String], complete: bool) {
    let meta = json!({
        "source": r.source,
        "manga": { "url": r.manga_url, "title": r.manga_title, "cover": r.manga_cover },
        "chapter": { "url": r.chapter_url, "name": r.chapter_name },
        "page_count": urls.len(),
        "pages": urls,
        "complete": complete,
    });
    storage::write_file(&format!("{}/meta.json", dir_of(r)), meta.to_string().as_bytes());
}

fn read_meta_pages(r: &Record) -> Option<Vec<String>> {
    let t = storage::read_string(&format!("{}/meta.json", dir_of(r)))?;
    let v: Value = serde_json::from_str(&t).ok()?;
    let pages = v.get("pages")?.as_array()?;
    let urls: Vec<String> = pages.iter().filter_map(|p| p.as_str().map(String::from)).collect();
    if urls.is_empty() { None } else { Some(urls) }
}

fn update(id: &str, f: impl FnOnce(&mut Record)) {
    let mut s = STATE.lock();
    if let Some(r) = s.records.iter_mut().find(|r| r.id == id) {
        f(r);
    }
}

fn finish_job(id: &str) {
    let mut s = STATE.lock();
    s.active.remove(id);
    save(&s);
}

struct Shared {
    src: Arc<dyn Source>,
    dir: String,
    urls: Vec<String>,
    have: Mutex<BTreeSet<usize>>,
    next: AtomicUsize,
    stop: Arc<AtomicBool>,
    failed: Mutex<Option<String>>,
    id: String,
}

fn worker(sh: Arc<Shared>) {
    loop {
        if sh.stop.load(Ordering::SeqCst) {
            return;
        }
        let i = sh.next.fetch_add(1, Ordering::SeqCst);
        if i >= sh.urls.len() {
            return;
        }
        if sh.have.lock().contains(&i) {
            continue;
        }
        let url = &sh.urls[i];
        let path = format!("{}/{}{}", sh.dir, page_prefix(i), &cache::ext_for(url)[1..]);
        let mut last = String::new();
        let mut ok = false;
        for attempt in 0..3 {
            if sh.stop.load(Ordering::SeqCst) {
                return;
            }
            match cache::download_to(sh.src.as_ref(), url, &path, &sh.stop) {
                Ok(()) => {
                    ok = true;
                    break;
                }
                Err(e) => {
                    last = e;
                    host::sleep_ms(500 * (attempt + 1));
                }
            }
        }
        if !ok {
            if !sh.stop.load(Ordering::SeqCst) {
                *sh.failed.lock() = Some(format!("第 {} 页：{last}", i + 1));
                sh.stop.store(true, Ordering::SeqCst);
            }
            return;
        }
        let done = {
            let mut h = sh.have.lock();
            h.insert(i);
            h.len() as u32
        };
        let every = done % 10 == 0;
        update(&sh.id, |r| r.done = done);
        if every {
            save(&STATE.lock());
        }
    }
}

fn run(id: &str) {
    // Wait for an old job of the same chapter that is still shutting down (pause + resume).
    for _ in 0..300 {
        if !STATE.lock().active.contains_key(id) {
            break;
        }
        host::sleep_ms(100);
    }
    let stop = Arc::new(AtomicBool::new(false));
    let rec = {
        let mut s = STATE.lock();
        s.scheduled.remove(id);
        let Some(r) = s.records.iter_mut().find(|r| r.id == id) else { return };
        if r.state != "queued" {
            return;
        }
        r.state = String::from("running");
        r.error = None;
        let rec = r.clone();
        s.active.insert(String::from(id), stop.clone());
        save(&s);
        rec
    };
    let fail = |msg: String| {
        update(id, |r| {
            if r.state == "running" {
                r.state = String::from("error");
                r.error = Some(msg);
            }
        });
        finish_job(id);
    };
    let Some(src) = source::get(&rec.source) else { return fail(format!("未知的源：{}", rec.source)) };
    let src: Arc<dyn Source> = Arc::from(src);
    let dir = dir_of(&rec);
    if let Err(e) = storage::make_dirs(&dir) {
        return fail(format!("无法创建下载目录（{}）：{dir}", host::strerror(e)));
    }
    let urls = match read_meta_pages(&rec) {
        Some(u) => u,
        None => match src.pages(&rec.chapter_url) {
            Ok(p) => {
                let u: Vec<String> = p.into_iter().map(|p| p.url).collect();
                write_meta(&rec, &u, false);
                u
            }
            Err(e) => return fail(e),
        },
    };
    let total = urls.len();
    update(id, |r| r.total = total as u32);
    // Images that are already on disk (finished files) count as done.
    let mut have = BTreeSet::new();
    let names: Vec<String> = host::list_dir(&dir).unwrap_or_default().into_iter().map(|(n, _)| n).collect();
    for i in 0..total {
        let p = page_prefix(i);
        if names.iter().any(|n| n.starts_with(&p) && !n.ends_with(".part") && !n.ends_with(".tmp")) {
            have.insert(i);
        }
    }
    update(id, |r| r.done = have.len() as u32);
    let sh = Arc::new(Shared {
        src,
        dir: dir.clone(),
        urls: urls.clone(),
        have: Mutex::new(have),
        next: AtomicUsize::new(0),
        stop: stop.clone(),
        failed: Mutex::new(None),
        id: String::from(id),
    });
    let mut handles = Vec::new();
    for _ in 0..chapter_threads().min(total.max(1)) {
        let sh2 = sh.clone();
        handles.push(host::spawn(STACK, move || worker(sh2)));
    }
    // Polling the stop flag of the queue state (pause/delete) is done by the workers.
    for h in handles {
        h.join();
    }
    let done = sh.have.lock().len();
    if let Some(e) = sh.failed.lock().clone() {
        return fail(e);
    }
    if stop.load(Ordering::SeqCst) {
        // Paused or deleted: the record already says so.
        update(id, |r| r.done = done as u32);
        return finish_job(id);
    }
    if done < total {
        return fail(String::from("部分图片没有下载完成"));
    }
    write_meta(&rec, &urls, true);
    update(id, |r| {
        r.state = String::from("done");
        r.done = total as u32;
        r.total = total as u32;
    });
    finish_job(id);
}
