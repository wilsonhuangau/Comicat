//! JSON stores in the data dir: library, history, read marks and settings. Everything is
//! cached in memory behind one lock and written atomically (`.tmp` + rename) on every change.

use alloc::collections::{BTreeMap, BTreeSet};
use alloc::format;
use alloc::string::String;
use alloc::vec::Vec;
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};

use crate::host;
use crate::storage;
use crate::sync::Mutex;

const HISTORY_CAP: usize = 500;

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct LibraryEntry {
    pub source: String,
    pub url: String,
    #[serde(default)]
    pub title: String,
    #[serde(default)]
    pub cover: String,
    #[serde(default)]
    pub added_at: i64,
    #[serde(default)]
    pub last_chapter_count: u32,
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct HistoryEntry {
    pub source: String,
    pub url: String,
    #[serde(default)]
    pub title: String,
    #[serde(default)]
    pub cover: String,
    #[serde(default)]
    pub chapter_url: String,
    #[serde(default)]
    pub chapter_name: String,
    #[serde(default)]
    pub page: u32,
    #[serde(default)]
    pub updated_at: i64,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(default)]
pub struct Settings {
    /// "paged_rtl" | "paged_ltr" | "webtoon"
    pub reader_mode: String,
    pub split_wide: bool,
    /// Reader rotation in degrees clockwise: 0 | 90 | 270 (holding the Switch vertically).
    pub reader_rotation: u32,
    pub crop_borders: bool,
    pub show_nsfw: bool,
    /// Ids of installed source plugins the user switched off (a new install is on).
    pub disabled_sources: Vec<String>,
    /// Images fetched at once while downloading (chapters go one at a time). Too many make the
    /// Switch run out of sockets/memory and sources refuse requests.
    pub download_threads: u32,
}

impl Default for Settings {
    fn default() -> Self {
        Settings {
            reader_mode: String::from("paged_rtl"),
            split_wide: false,
            reader_rotation: 0,
            crop_borders: false,
            show_nsfw: false,
            disabled_sources: Vec::new(),
            download_threads: 2,
        }
    }
}

#[derive(Default)]
struct State {
    loaded: bool,
    library: Vec<LibraryEntry>,
    history: Vec<HistoryEntry>,
    /// manga key ("source|url") -> read chapter urls
    read: BTreeMap<String, BTreeSet<String>>,
    settings: Settings,
}

static STATE: Mutex<State> = Mutex::new(State {
    loaded: false,
    library: Vec::new(),
    history: Vec::new(),
    read: BTreeMap::new(),
    settings: Settings {
        reader_mode: String::new(),
        split_wide: false,
        reader_rotation: 0,
        crop_borders: false,
        show_nsfw: false,
        disabled_sources: Vec::new(),
        download_threads: 2,
    },
});

fn p(name: &str) -> String {
    storage::data_path(name)
}

fn load<T: for<'de> Deserialize<'de> + Default>(name: &str) -> T {
    storage::read_string(&p(name)).and_then(|t| serde_json::from_str(&t).ok()).unwrap_or_default()
}

fn save<T: Serialize>(name: &str, v: &T) {
    match serde_json::to_string(v) {
        Ok(t) => {
            if !storage::write_file(&p(name), t.as_bytes()) {
                host::log(host::LogLevel::Warning, &format!("cannot write {name}"));
            }
        }
        Err(_) => {}
    }
}

fn ensure(s: &mut State) {
    if s.loaded {
        return;
    }
    s.loaded = true;
    s.library = load("library.json");
    s.history = load("history.json");
    s.read = load("read.json");
    s.settings = load("settings.json");
}

/// Drops the in-memory copies (the data dir changed); they reload on next use.
pub fn reset() {
    let mut s = STATE.lock();
    *s = State::default();
}

fn manga_key(source: &str, url: &str) -> String {
    format!("{source}|{url}")
}

// ---------- settings ------------------------------------------------------------------------

pub fn settings() -> Settings {
    let mut s = STATE.lock();
    ensure(&mut s);
    s.settings.clone()
}

/// Merges the given keys into the settings (unknown keys are ignored, wrong types rejected).
pub fn settings_set(patch: &Value) -> Result<Settings, String> {
    let mut s = STATE.lock();
    ensure(&mut s);
    let mut cur = serde_json::to_value(&s.settings).unwrap_or(Value::Null);
    if let (Some(c), Some(pt)) = (cur.as_object_mut(), patch.as_object()) {
        for (k, v) in pt {
            if c.contains_key(k) {
                c.insert(k.clone(), v.clone());
            }
        }
    }
    let new: Settings = serde_json::from_value(cur).map_err(|e| format!("设置格式错误：{e}"))?;
    s.settings = new.clone();
    save("settings.json", &s.settings);
    Ok(new)
}

// ---------- library -------------------------------------------------------------------------

pub fn library_list() -> Vec<LibraryEntry> {
    let mut s = STATE.lock();
    ensure(&mut s);
    s.library.clone()
}

pub fn library_contains(source: &str, url: &str) -> bool {
    let mut s = STATE.lock();
    ensure(&mut s);
    s.library.iter().any(|e| e.source == source && e.url == url)
}

pub fn library_add(mut e: LibraryEntry) -> Vec<LibraryEntry> {
    let mut s = STATE.lock();
    ensure(&mut s);
    if let Some(old) = s.library.iter_mut().find(|x| x.source == e.source && x.url == e.url) {
        // Already a favourite: refresh the display fields only.
        if !e.title.is_empty() {
            old.title = e.title;
        }
        if !e.cover.is_empty() {
            old.cover = e.cover;
        }
    } else {
        if e.added_at == 0 {
            e.added_at = host::unix_secs();
        }
        s.library.insert(0, e);
    }
    save("library.json", &s.library);
    s.library.clone()
}

pub fn library_remove(source: &str, url: &str) -> Vec<LibraryEntry> {
    let mut s = STATE.lock();
    ensure(&mut s);
    s.library.retain(|e| !(e.source == source && e.url == url));
    save("library.json", &s.library);
    s.library.clone()
}

/// Records the chapter count of a fresh chapter list.
pub fn library_set_chapter_count(source: &str, url: &str, n: u32) {
    let mut s = STATE.lock();
    ensure(&mut s);
    if let Some(e) = s.library.iter_mut().find(|x| x.source == source && x.url == url) {
        if e.last_chapter_count != n {
            e.last_chapter_count = n;
            save("library.json", &s.library);
        }
    }
}

// ---------- history -------------------------------------------------------------------------

pub fn history_list() -> Vec<HistoryEntry> {
    let mut s = STATE.lock();
    ensure(&mut s);
    s.history.clone()
}

pub fn history_get(source: &str, url: &str) -> Option<HistoryEntry> {
    let mut s = STATE.lock();
    ensure(&mut s);
    s.history.iter().find(|e| e.source == source && e.url == url).cloned()
}

pub fn history_save(mut e: HistoryEntry) -> Vec<HistoryEntry> {
    let mut s = STATE.lock();
    ensure(&mut s);
    if e.updated_at == 0 {
        e.updated_at = host::unix_secs();
    }
    s.history.retain(|x| !(x.source == e.source && x.url == e.url));
    s.history.insert(0, e);
    s.history.truncate(HISTORY_CAP);
    save("history.json", &s.history);
    s.history.clone()
}

pub fn history_remove(source: &str, url: &str) -> Vec<HistoryEntry> {
    let mut s = STATE.lock();
    ensure(&mut s);
    s.history.retain(|e| !(e.source == source && e.url == url));
    save("history.json", &s.history);
    s.history.clone()
}

// ---------- read marks ----------------------------------------------------------------------

pub fn read_list(source: &str, manga_url: &str) -> Vec<String> {
    let mut s = STATE.lock();
    ensure(&mut s);
    s.read.get(&manga_key(source, manga_url)).map(|set| set.iter().cloned().collect()).unwrap_or_default()
}

pub fn mark_read(source: &str, manga_url: &str, chapters: &[String], read: bool) {
    let mut s = STATE.lock();
    ensure(&mut s);
    let key = manga_key(source, manga_url);
    let set = s.read.entry(key.clone()).or_default();
    for c in chapters {
        if read {
            set.insert(c.clone());
        } else {
            set.remove(c);
        }
    }
    if set.is_empty() {
        s.read.remove(&key);
    }
    save("read.json", &s.read);
}

pub fn settings_json() -> Value {
    serde_json::to_value(settings()).unwrap_or_else(|_| json!({}))
}
