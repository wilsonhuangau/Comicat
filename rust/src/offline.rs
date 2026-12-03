//! Offline copies of manga pages: every details answer is kept as
//! `<data>/offline/<source>/<fnv(url)>.json` and used when the source cannot be reached, so
//! favourites and downloaded chapters open without network. A manga with downloads but no copy
//! gets a page built from its download records. Covers of favourites and downloads are kept
//! out of the image cache's eviction (`pinned`).

use alloc::collections::BTreeSet;
use alloc::format;
use alloc::string::String;
use alloc::sync::Arc;
use alloc::vec::Vec;
use core::sync::atomic::AtomicBool;

use serde::{Deserialize, Serialize};

use crate::cache;
use crate::downloads;
use crate::host;
use crate::model::{Chapter, MangaDetails};
use crate::pool;
use crate::source;
use crate::storage;
use crate::stores;
use crate::util::fnv1a;

#[derive(Serialize, Deserialize)]
struct Copy {
    details: MangaDetails,
    chapters: Vec<Chapter>,
    saved_at: i64,
}

fn path(source: &str, url: &str) -> String {
    storage::data_path(&format!("offline/{source}/{}.json", fnv1a(url)))
}

pub fn save(source: &str, url: &str, details: &MangaDetails, chapters: &[Chapter]) {
    let copy = Copy { details: details.clone(), chapters: chapters.to_vec(), saved_at: host::unix_secs() };
    if let Ok(text) = serde_json::to_string(&copy) {
        let _ = storage::make_dirs(&storage::data_path(&format!("offline/{source}")));
        storage::write_file(&path(source, url), text.as_bytes());
    }
}

/// The saved page, else one made from the downloads of this manga.
pub fn load(source: &str, url: &str) -> Option<(MangaDetails, Vec<Chapter>)> {
    if let Some(c) = storage::read_string(&path(source, url)).and_then(|t| serde_json::from_str::<Copy>(&t).ok()) {
        return Some((c.details, c.chapters));
    }
    from_downloads(source, url)
}

fn from_downloads(source: &str, url: &str) -> Option<(MangaDetails, Vec<Chapter>)> {
    let recs: Vec<downloads::Record> = downloads::list().into_iter().filter(|r| r.source == source && r.manga_url == url && r.state == "done").collect();
    let first = recs.first()?;
    let lib = stores::library_list().into_iter().find(|e| e.source == source && e.url == url);
    let d = MangaDetails {
        source: String::from(source),
        url: String::from(url),
        title: if first.manga_title.is_empty() { lib.as_ref().map(|e| e.title.clone()).unwrap_or_default() } else { first.manga_title.clone() },
        cover: if first.manga_cover.is_empty() { lib.as_ref().map(|e| e.cover.clone()).unwrap_or_default() } else { first.manga_cover.clone() },
        description: String::from("（离线：只有已下载的章节）"),
        ..Default::default()
    };
    // Records are queued oldest first; pages list chapters newest first.
    let chapters = recs.iter().rev().map(|r| Chapter { url: r.chapter_url.clone(), name: r.chapter_name.clone(), ..Default::default() }).collect();
    Some((d, chapters))
}

/// Fetches and keeps the page and cover of a manga (in the background).
pub fn keep(source: &str, url: &str, cover: &str) {
    let (source, url, cover) = (String::from(source), String::from(url), String::from(cover));
    pool::general(move || keep_now(&source, &url, &cover));
}

fn keep_now(source_id: &str, url: &str, cover: &str) {
    let Some(src) = source::get(source_id) else { return };
    let none = Arc::new(AtomicBool::new(false));
    if let Ok((mut d, chapters)) = src.details(url) {
        d.url = String::from(url);
        d.source = String::from(source_id);
        save(source_id, url, &d, &chapters);
        stores::library_set_chapter_count(source_id, url, chapters.len() as u32);
        if !d.cover.is_empty() {
            let _ = cache::image(source_id, &d.cover, &none);
        }
    }
    if !cover.is_empty() {
        let _ = cache::image(source_id, cover, &none);
    }
}

/// Every favourite, one by one at startup: refreshes its offline copy and chapter count (which
/// arms the 书架 mark when chapters were added). 18+ sources only when they are shown.
pub fn keep_library() {
    pool::general(|| {
        let show_nsfw = stores::settings().show_nsfw;
        for e in stores::library_list() {
            if source::get(&e.source).map_or(false, |s| s.nsfw() && !show_nsfw) {
                continue;
            }
            keep_now(&e.source, &e.url, &e.cover);
        }
    });
}

/// Cache files of covers that must stay: favourites (list and page covers) and downloads.
pub fn pinned() -> BTreeSet<String> {
    let mut out = BTreeSet::new();
    for e in stores::library_list() {
        if !e.cover.is_empty() {
            out.insert(cache::path_for(&e.cover));
        }
        if let Some((d, _)) = load(&e.source, &e.url) {
            if !d.cover.is_empty() {
                out.insert(cache::path_for(&d.cover));
            }
        }
    }
    for r in downloads::list() {
        if !r.manga_cover.is_empty() {
            out.insert(cache::path_for(&r.manga_cover));
        }
    }
    out
}
