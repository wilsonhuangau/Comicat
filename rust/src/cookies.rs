//! Per-source cookie jar (source -> host -> name -> value), kept in memory and persisted to
//! `cookies.json`. libcurl's own cookie engine is off, so what is sent is exactly what is here.

use alloc::collections::BTreeMap;
use alloc::string::String;

use crate::storage;
use crate::sync::Mutex;

type Jar = BTreeMap<String, BTreeMap<String, BTreeMap<String, String>>>;

struct State {
    loaded: bool,
    jar: Jar,
}

static STATE: Mutex<State> = Mutex::new(State { loaded: false, jar: BTreeMap::new() });

fn path() -> String {
    storage::data_path("cookies.json")
}

fn ensure(s: &mut State) {
    if !s.loaded {
        s.loaded = true;
        if let Some(t) = storage::read_string(&path()) {
            s.jar = serde_json::from_str(&t).unwrap_or_default();
        }
    }
}

/// Forgets the in-memory jar so the next use reloads it from the (possibly new) data folder.
pub fn reset() {
    let mut s = STATE.lock();
    s.loaded = false;
    s.jar.clear();
}

fn save(s: &State) {
    if let Ok(t) = serde_json::to_string(&s.jar) {
        storage::write_file(&path(), t.as_bytes());
    }
}

/// `name=value; name2=value2` for a request to `host`, or "".
pub fn header_for(source: &str, host: &str) -> String {
    let mut s = STATE.lock();
    ensure(&mut s);
    let Some(h) = s.jar.get(source).and_then(|m| m.get(host)) else { return String::new() };
    let parts: alloc::vec::Vec<String> = h.iter().map(|(k, v)| alloc::format!("{k}={v}")).collect();
    parts.join("; ")
}

pub fn get(source: &str, host: &str, name: &str) -> Option<String> {
    let mut s = STATE.lock();
    ensure(&mut s);
    s.jar.get(source)?.get(host)?.get(name).cloned()
}

/// Stores the name=value part of Set-Cookie lines. `only`: keep just cookies with this name.
/// A cookie with an empty value or `Max-Age=0` deletes it.
pub fn store(source: &str, host: &str, set_cookies: &[String], only: Option<&str>) {
    if set_cookies.is_empty() {
        return;
    }
    let mut s = STATE.lock();
    ensure(&mut s);
    let mut changed = false;
    for line in set_cookies {
        let mut parts = line.split(';');
        let Some(pair) = parts.next() else { continue };
        let Some(eq) = pair.find('=') else { continue };
        let name = pair[..eq].trim();
        let value = pair[eq + 1..].trim();
        if name.is_empty() || only.map(|o| o != name).unwrap_or(false) {
            continue;
        }
        let expired = parts.any(|a| {
            let a = a.trim().to_ascii_lowercase();
            a == "max-age=0" || a.starts_with("max-age=-")
        });
        let h = s.jar.entry(String::from(source)).or_default().entry(String::from(host)).or_default();
        if expired || value.is_empty() {
            changed |= h.remove(name).is_some();
        } else if h.get(name).map(|v| v.as_str()) != Some(value) {
            h.insert(String::from(name), String::from(value));
            changed = true;
        }
    }
    if changed {
        save(&s);
    }
}

#[allow(dead_code)]
pub fn clear(source: &str) {
    let mut s = STATE.lock();
    ensure(&mut s);
    if s.jar.remove(source).is_some() {
        save(&s);
    }
}
