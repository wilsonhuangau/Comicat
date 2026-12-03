//! Source plugins. Comicat ships without any manga source: a source is a WebAssembly module
//! (built with the SDK in `plugins/sdk`) that the user installs from a source repository they
//! enter, or copies into `<data>/plugins/`. Modules run in the wasmi interpreter and reach the
//! network, HTML parsing, settings and cookies only through the host functions below.
//!
//! ABI version 1 (see `plugins/sdk/src/lib.rs`): the plugin exports `comicat_abi`,
//! `comicat_alloc`, `comicat_call` and `comicat_result`; the host provides `comicat.host_call`
//! and `comicat.host_take`. Requests and answers are frames: u32 LE JSON length, JSON, bytes.
//!
//! A repository is a folder (or a GitHub repository) with an `index.json`:
//! `{"name": .., "sources": [{"id", "name", "version", "nsfw", "file", "sha256"}]}` (a bare
//! array of entries works too); `file` is relative to the index.

use alloc::boxed::Box;
use alloc::collections::BTreeMap;
use alloc::format;
use alloc::string::{String, ToString};
use alloc::sync::Arc;
use alloc::vec::Vec;

use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use wasmi::{Caller, Engine, Extern, Linker, Memory, Module, Store, StoreLimits, StoreLimitsBuilder, TypedFunc};

use crate::host;
use crate::http::{self, Request};
use crate::model::*;
use crate::net::{self, Policy};
use crate::ratelimit::Rate;
use crate::source::Source;
use crate::storage;
use crate::sync::{Lazy, Mutex};
use crate::util;
use crate::xml::{Doc, NodeRef};

pub const ABI_VERSION: i32 = 1;
const DIR: &str = "plugins";
const REPO_FILE: &str = "plugin_repo.txt";
const SETTINGS_FILE: &str = "plugin_settings.json";
/// Linear memory one plugin instance may use.
const MEMORY_LIMIT: usize = 96 * 1024 * 1024;
/// Idle instances kept per plugin (more are created while calls overlap).
const POOL_KEEP: usize = 4;

static ENGINE: Lazy<Engine> = Lazy::new(Engine::default);

// ---------- plugin info -----------------------------------------------------------------------

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct SettingDef {
    pub key: String,
    pub title: String,
    #[serde(default)]
    pub kind: String,
    #[serde(default)]
    pub default: String,
    #[serde(default)]
    pub hint: String,
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct Info {
    pub id: String,
    pub name: String,
    #[serde(default)]
    pub version: String,
    #[serde(default)]
    pub nsfw: bool,
    #[serde(default)]
    pub filters: Vec<FilterDef>,
    #[serde(default)]
    pub settings: Vec<SettingDef>,
    #[serde(default)]
    pub force_http11: bool,
}

fn valid_id(id: &str) -> bool {
    !id.is_empty() && id.len() <= 40 && id.bytes().all(|c| c.is_ascii_lowercase() || c.is_ascii_digit() || c == b'_' || c == b'-')
}

// ---------- host state and functions ----------------------------------------------------------

struct HostState {
    plugin: String,
    pending: Vec<u8>,
    /// Documents parsed during the current call (index + 1 = id), freed when it ends.
    docs: Vec<Option<Doc>>,
    /// (doc index, node) per node id (index + 1).
    nodes: Vec<(usize, NodeRef)>,
    limits: StoreLimits,
}

fn frame(head: &Value, bytes: &[u8]) -> Vec<u8> {
    let h = serde_json::to_vec(head).unwrap_or_default();
    let mut out = Vec::with_capacity(4 + h.len() + bytes.len());
    out.extend_from_slice(&(h.len() as u32).to_le_bytes());
    out.extend_from_slice(&h);
    out.extend_from_slice(bytes);
    out
}

fn unframe(b: &[u8]) -> (Value, &[u8]) {
    if b.len() < 4 {
        return (Value::Null, &[]);
    }
    let n = (u32::from_le_bytes([b[0], b[1], b[2], b[3]]) as usize).min(b.len() - 4);
    (serde_json::from_slice(&b[4..4 + n]).unwrap_or(Value::Null), &b[4 + n..])
}

fn st<'a>(v: &'a Value, k: &str) -> &'a str {
    v.get(k).and_then(Value::as_str).unwrap_or("")
}

fn node_of(state: &HostState, v: &Value) -> Option<NodeRef> {
    let id = v.get("node").and_then(Value::as_u64)? as usize;
    let (d, n) = *state.nodes.get(id.checked_sub(1)?)?;
    state.docs.get(d)?.as_ref().map(|_| n)
}

fn host_op(state: &mut HostState, req: &Value, bytes: &[u8]) -> (Value, Vec<u8>) {
    match st(req, "op") {
        "http" => {
            let mut r = Request::get(st(req, "url"));
            let m = st(req, "method");
            if !m.is_empty() {
                r.method = m.to_ascii_uppercase();
            }
            r.headers = http::headers_from_json(req.get("headers").unwrap_or(&Value::Null));
            r.body = bytes.to_vec();
            r.timeout_sec = req.get("timeout").and_then(Value::as_i64).unwrap_or(20).clamp(1, 120);
            r.http11 = req.get("http11").and_then(Value::as_bool).unwrap_or(false);
            let rate = req.get("rate").and_then(|x| {
                Some(Rate { permits: x.get("permits")?.as_u64()? as u32, period_ms: x.get("period_ms")?.as_u64()? as u32 })
            });
            let only = req.get("only_cookie").and_then(Value::as_str).map(String::from);
            let plugin = state.plugin.clone();
            let res = net::send(&Policy { source: &plugin, rate, only_cookie: only.as_deref() }, r);
            let head = json!({
                "status": res.status, "url": res.effective_url, "error": res.error,
                "headers": res.headers.iter().map(|(k, v)| json!([k, v])).collect::<Vec<_>>(),
                "set_cookies": res.set_cookies,
            });
            (head, res.body)
        }
        "url_resolve" => (json!({ "url": http::url_resolve(st(req, "base"), st(req, "rel")) }), Vec::new()),
        "cookie_get" => (json!({ "value": crate::cookies::get(&state.plugin, st(req, "host"), st(req, "name")) }), Vec::new()),
        "setting_get" => (json!({ "value": setting_value(&state.plugin, st(req, "key")) }), Vec::new()),
        "setting_set" => {
            set_setting(&state.plugin, st(req, "key"), st(req, "value"));
            (json!({}), Vec::new())
        }
        "log" => {
            let level = match req.get("level").and_then(Value::as_u64).unwrap_or(2) {
                0 => host::LogLevel::Error,
                1 => host::LogLevel::Warning,
                2 => host::LogLevel::Info,
                _ => host::LogLevel::Debug,
            };
            host::log(level, &format!("[{}] {}", state.plugin, util::clip(st(req, "msg"), 2000)));
            (json!({}), Vec::new())
        }
        "time" => (json!({ "now_ms": host::now_ms(), "unix_secs": host::unix_secs() }), Vec::new()),
        "html_parse" => {
            let url = st(req, "url");
            let doc = match st(req, "encoding") {
                "" => Doc::parse(bytes, url),
                _ => Doc::parse_utf8(&String::from_utf8_lossy(bytes), url),
            };
            if !doc.ok() {
                return (json!({ "doc": 0 }), Vec::new());
            }
            state.docs.push(Some(doc));
            (json!({ "doc": state.docs.len() }), Vec::new())
        }
        "html_free" => {
            if let Some(d) = req.get("doc").and_then(Value::as_u64).and_then(|d| (d as usize).checked_sub(1)) {
                if let Some(slot) = state.docs.get_mut(d) {
                    *slot = None;
                }
            }
            (json!({}), Vec::new())
        }
        "xpath" => {
            let Some(d) = req.get("doc").and_then(Value::as_u64).and_then(|d| (d as usize).checked_sub(1)) else {
                return (json!({ "nodes": [] }), Vec::new());
            };
            let base = req.get("base").filter(|b| !b.is_null()).and_then(|b| node_of(state, &json!({ "node": b })));
            let found = match state.docs.get(d).and_then(|x| x.as_ref()) {
                Some(doc) => doc.query(st(req, "expr"), base),
                None => Vec::new(),
            };
            let mut ids = Vec::with_capacity(found.len());
            for n in found {
                state.nodes.push((d, n));
                ids.push(state.nodes.len());
            }
            (json!({ "nodes": ids }), Vec::new())
        }
        "node_text" => (json!({ "text": node_of(state, req).map(|n| n.text()).unwrap_or_default() }), Vec::new()),
        "node_attr" => (json!({ "text": node_of(state, req).map(|n| n.attr(st(req, "name"))).unwrap_or_default() }), Vec::new()),
        op => (json!({ "error": format!("unknown host op {op}") }), Vec::new()),
    }
}

fn memory_of(caller: &Caller<'_, HostState>) -> Option<Memory> {
    caller.get_export("memory").and_then(Extern::into_memory)
}

fn linker() -> Linker<HostState> {
    let mut l = Linker::<HostState>::new(&ENGINE);
    let _ = l.func_wrap("comicat", "host_call", |mut caller: Caller<'_, HostState>, ptr: i32, len: i32| -> i32 {
        let Some(mem) = memory_of(&caller) else { return -1 };
        let mut buf = alloc::vec![0u8; len.max(0) as usize];
        if mem.read(&caller, ptr as u32 as usize, &mut buf).is_err() {
            return -1;
        }
        let (req, bytes) = unframe(&buf);
        let (head, out) = host_op(caller.data_mut(), &req, bytes);
        let f = frame(&head, &out);
        let n = f.len() as i32;
        caller.data_mut().pending = f;
        n
    });
    let _ = l.func_wrap("comicat", "host_take", |mut caller: Caller<'_, HostState>, ptr: i32| {
        let Some(mem) = memory_of(&caller) else { return };
        let data = core::mem::take(&mut caller.data_mut().pending);
        let _ = mem.write(&mut caller, ptr as u32 as usize, &data);
    });
    l
}

// ---------- instances -------------------------------------------------------------------------

struct Inst {
    store: Store<HostState>,
    memory: Memory,
    alloc: TypedFunc<i32, i32>,
    call: TypedFunc<(i32, i32), i32>,
    result: TypedFunc<(), i32>,
}

/// An instance holds libxml2 documents only during a call, on the thread running it; between
/// calls it sits in the pool behind a mutex.
struct SendInst(Inst);
unsafe impl Send for SendInst {}

fn instantiate(module: &Module, plugin: &str) -> Result<Inst> {
    let state = HostState {
        plugin: String::from(plugin),
        pending: Vec::new(),
        docs: Vec::new(),
        nodes: Vec::new(),
        limits: StoreLimitsBuilder::new().memory_size(MEMORY_LIMIT).build(),
    };
    let mut store = Store::new(&ENGINE, state);
    store.limiter(|s| &mut s.limits);
    let instance = linker().instantiate_and_start(&mut store, module).map_err(|e| format!("插件无法载入：{e}"))?;
    let abi = instance.get_typed_func::<(), i32>(&store, "comicat_abi").map_err(|_| String::from("不是漫猫的源插件（缺少 comicat_abi）"))?;
    let v = abi.call(&mut store, ()).map_err(|e| format!("插件出错：{e}"))?;
    if v != ABI_VERSION {
        return Err(format!("插件接口版本 {v} 不受支持（需要 {ABI_VERSION}），请更新漫猫或这个源"));
    }
    let memory = instance.get_memory(&store, "memory").ok_or_else(|| String::from("插件缺少 memory"))?;
    let f = |name: &str| format!("插件缺少 {name}");
    Ok(Inst {
        alloc: instance.get_typed_func(&store, "comicat_alloc").map_err(|_| f("comicat_alloc"))?,
        call: instance.get_typed_func(&store, "comicat_call").map_err(|_| f("comicat_call"))?,
        result: instance.get_typed_func(&store, "comicat_result").map_err(|_| f("comicat_result"))?,
        memory,
        store,
    })
}

impl Inst {
    fn invoke(&mut self, input: &[u8]) -> Result<Value> {
        let p = self.alloc.call(&mut self.store, input.len() as i32).map_err(|e| format!("插件出错：{e}"))?;
        self.memory.write(&mut self.store, p as u32 as usize, input).map_err(|_| String::from("插件内存错误"))?;
        let r = self.call.call(&mut self.store, (p, input.len() as i32));
        // Free this call's documents whatever happened.
        let st = self.store.data_mut();
        st.docs.clear();
        st.nodes.clear();
        st.pending = Vec::new();
        let n = r.map_err(|e| format!("插件出错：{e}"))?;
        let rp = self.result.call(&mut self.store, ()).map_err(|e| format!("插件出错：{e}"))?;
        let mut out = alloc::vec![0u8; n.max(0) as usize];
        self.memory.read(&self.store, rp as u32 as usize, &mut out).map_err(|_| String::from("插件内存错误"))?;
        let v: Value = serde_json::from_slice(&out).map_err(|_| String::from("插件返回的不是 JSON"))?;
        if let Some(e) = v.get("err") {
            return Err(e.as_str().map(String::from).unwrap_or_else(|| e.to_string()));
        }
        Ok(v.get("ok").cloned().unwrap_or(Value::Null))
    }
}

pub struct Plugin {
    pub info: Info,
    id: &'static str,
    name: &'static str,
    module: Module,
    pool: Mutex<Vec<SendInst>>,
}

impl Plugin {
    /// Compiles and checks a module, reading its info.
    fn load(bytes: &[u8]) -> Result<Plugin> {
        let module = Module::new(&ENGINE, bytes).map_err(|e| format!("不是有效的 WebAssembly 模块：{e}"))?;
        let mut inst = instantiate(&module, "")?;
        let v = inst.invoke(br#"{"m":"info"}"#)?;
        let info: Info = serde_json::from_value(v).map_err(|e| format!("插件信息格式错误：{e}"))?;
        if !valid_id(&info.id) {
            return Err(format!("插件 id 不合法：{}", info.id));
        }
        inst.store.data_mut().plugin = info.id.clone();
        // Leaked once per load: `Source` hands out 'static names.
        let id: &'static str = Box::leak(info.id.clone().into_boxed_str());
        let name: &'static str = Box::leak(info.name.clone().into_boxed_str());
        Ok(Plugin { info, id, name, module, pool: Mutex::new(alloc::vec![SendInst(inst)]) })
    }

    fn call(&self, req: Value) -> Result<Value> {
        let inst = self.pool.lock().pop();
        let mut inst = match inst {
            Some(i) => i,
            None => SendInst(instantiate(&self.module, self.id)?),
        };
        let input = serde_json::to_vec(&req).unwrap_or_default();
        let r = inst.0.invoke(&input);
        // A trapped instance may be in any state: drop it. Errors the plugin returned are fine.
        let trapped = matches!(&r, Err(e) if e.starts_with("插件出错") || e.starts_with("插件内存"));
        if !trapped {
            let mut p = self.pool.lock();
            if p.len() < POOL_KEEP {
                p.push(inst);
            }
        }
        r
    }

    fn call_as<T: for<'de> Deserialize<'de>>(&self, req: Value) -> Result<T> {
        let v = self.call(req)?;
        serde_json::from_value(v).map_err(|e| format!("插件返回格式错误：{e}"))
    }
}

/// A plugin as a [`Source`].
pub struct PluginSource(pub Arc<Plugin>);

impl Source for PluginSource {
    fn id(&self) -> &'static str {
        self.0.id
    }
    fn name(&self) -> &'static str {
        self.0.name
    }
    fn nsfw(&self) -> bool {
        self.0.info.nsfw
    }
    fn filters(&self) -> Vec<FilterDef> {
        self.0.info.filters.clone()
    }
    fn popular(&self, page: u32) -> Result<MangaPage> {
        self.0.call_as(json!({ "m": "popular", "page": page }))
    }
    fn latest(&self, page: u32) -> Result<MangaPage> {
        self.0.call_as(json!({ "m": "latest", "page": page }))
    }
    fn search(&self, page: u32, query: &str, filters: &FilterState) -> Result<MangaPage> {
        self.0.call_as(json!({ "m": "search", "page": page, "query": query, "filters": filters }))
    }
    fn details(&self, manga_url: &str) -> Result<(MangaDetails, Vec<Chapter>)> {
        #[derive(Deserialize)]
        struct D {
            details: MangaDetails,
            chapters: Vec<Chapter>,
        }
        let d: D = self.0.call_as(json!({ "m": "details", "url": manga_url }))?;
        Ok((d.details, d.chapters))
    }
    fn pages(&self, chapter_url: &str) -> Result<Vec<PageImage>> {
        self.0.call_as(json!({ "m": "pages", "url": chapter_url }))
    }
    fn image_headers(&self, image_url: &str) -> Vec<(String, String)> {
        self.0.call_as(json!({ "m": "image_headers", "url": image_url })).unwrap_or_default()
    }
    fn image_rate(&self, image_url: &str) -> Option<Rate> {
        #[derive(Deserialize)]
        struct R {
            permits: u32,
            period_ms: u32,
        }
        let r: Option<R> = self.0.call_as(json!({ "m": "image_rate", "url": image_url })).ok().flatten();
        r.map(|r| Rate { permits: r.permits, period_ms: r.period_ms })
    }
    fn force_http11(&self) -> bool {
        self.0.info.force_http11
    }
}

// ---------- registry --------------------------------------------------------------------------

struct Registry {
    plugins: Vec<Arc<Plugin>>,
    /// (file, error) of modules that did not load.
    errors: Vec<(String, String)>,
}

static REGISTRY: Mutex<Registry> = Mutex::new(Registry { plugins: Vec::new(), errors: Vec::new() });

fn dir() -> String {
    storage::data_path(DIR)
}

/// (Re)loads every `<data>/plugins/*.wasm`.
pub fn load_all() {
    let mut plugins: Vec<Arc<Plugin>> = Vec::new();
    let mut errors = Vec::new();
    let mut files: Vec<String> = host::list_dir(&dir()).unwrap_or_default().into_iter().filter(|(n, d)| !d && n.ends_with(".wasm")).map(|(n, _)| n).collect();
    files.sort();
    for f in files {
        let Some(bytes) = storage::read_file(&format!("{}/{f}", dir())) else { continue };
        match Plugin::load(&bytes) {
            Ok(p) if plugins.iter().any(|x| x.info.id == p.info.id) => errors.push((f, format!("和另一个插件的 id 重复：{}", p.info.id))),
            Ok(p) => {
                host::log(host::LogLevel::Info, &format!("plugin {} {} loaded from {f}", p.info.id, p.info.version));
                plugins.push(Arc::new(p));
            }
            Err(e) => {
                host::log(host::LogLevel::Warning, &format!("plugin {f}: {e}"));
                errors.push((f, e));
            }
        }
    }
    let mut r = REGISTRY.lock();
    r.plugins = plugins;
    r.errors = errors;
}

pub fn sources() -> Vec<Box<dyn Source>> {
    REGISTRY.lock().plugins.iter().map(|p| Box::new(PluginSource(p.clone())) as Box<dyn Source>).collect()
}

pub fn get(id: &str) -> Option<Box<dyn Source>> {
    REGISTRY.lock().plugins.iter().find(|p| p.info.id == id).map(|p| Box::new(PluginSource(p.clone())) as Box<dyn Source>)
}

fn plugin(id: &str) -> Option<Arc<Plugin>> {
    REGISTRY.lock().plugins.iter().find(|p| p.info.id == id).cloned()
}

/// Installed plugins and load errors, for the UI.
pub fn installed_json() -> Value {
    let r = REGISTRY.lock();
    json!({
        "plugins": r.plugins.iter().map(|p| json!({
            "id": p.info.id, "name": p.info.name, "version": p.info.version, "nsfw": p.info.nsfw,
            "has_settings": !p.info.settings.is_empty(),
        })).collect::<Vec<_>>(),
        "errors": r.errors.iter().map(|(f, e)| json!({ "file": f, "error": e })).collect::<Vec<_>>(),
    })
}

// ---------- settings --------------------------------------------------------------------------

static SETTINGS: Lazy<Mutex<Option<BTreeMap<String, BTreeMap<String, String>>>>> = Lazy::new(|| Mutex::new(None));

fn with_settings<R>(f: impl FnOnce(&mut BTreeMap<String, BTreeMap<String, String>>) -> R) -> R {
    let mut g = SETTINGS.lock();
    if g.is_none() {
        *g = Some(storage::read_string(&storage::data_path(SETTINGS_FILE)).and_then(|t| serde_json::from_str(&t).ok()).unwrap_or_default());
    }
    f(g.as_mut().unwrap())
}

/// Forgets the cached settings (a new data dir).
pub fn reset() {
    *SETTINGS.lock() = None;
}

/// What the user set, or None (the plugin then uses its default).
pub fn setting_value(plugin: &str, key: &str) -> Option<String> {
    with_settings(|m| m.get(plugin).and_then(|s| s.get(key)).cloned())
}

pub fn set_setting(plugin: &str, key: &str, value: &str) {
    with_settings(|m| {
        m.entry(String::from(plugin)).or_default().insert(String::from(key), String::from(value));
        if let Ok(t) = serde_json::to_string(m) {
            storage::write_file(&storage::data_path(SETTINGS_FILE), t.as_bytes());
        }
    });
}

/// The settings of a plugin with their current values.
pub fn settings_json(id: &str) -> Result<Value> {
    let p = plugin(id).ok_or_else(|| format!("没有安装这个源：{id}"))?;
    Ok(Value::Array(
        p.info
            .settings
            .iter()
            .map(|d| json!({ "key": d.key, "title": d.title, "kind": d.kind, "hint": d.hint, "default": d.default,
                             "value": setting_value(id, &d.key).unwrap_or_else(|| d.default.clone()) }))
            .collect(),
    ))
}

// ---------- repository ------------------------------------------------------------------------

pub fn repo() -> String {
    storage::read_string(&storage::data_path(REPO_FILE)).map(|t| String::from(t.trim())).unwrap_or_default()
}

pub fn set_repo(url: &str) {
    storage::write_file(&storage::data_path(REPO_FILE), url.trim().as_bytes());
}

/// URL of a repository's `index.json`. A GitHub repository page
/// (`https://github.com/owner/repo`, optionally `/tree/<branch>/<dir>`) maps to its raw files.
pub fn index_url(repo: &str) -> String {
    let r = repo.trim().trim_end_matches('/');
    if r.ends_with(".json") {
        return String::from(r);
    }
    if let Some(rest) = r.strip_prefix("https://github.com/") {
        let parts: Vec<&str> = rest.split('/').collect();
        if parts.len() >= 2 {
            let (owner, name) = (parts[0], parts[1].trim_end_matches(".git"));
            let (branch, sub) = if parts.len() >= 4 && parts[2] == "tree" { (parts[3], parts[4..].join("/")) } else { ("main", String::new()) };
            let sub = if sub.is_empty() { sub } else { format!("{sub}/") };
            return format!("https://raw.githubusercontent.com/{owner}/{name}/{branch}/{sub}index.json");
        }
    }
    format!("{r}/index.json")
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct IndexEntry {
    pub id: String,
    #[serde(default)]
    pub name: String,
    #[serde(default)]
    pub version: String,
    #[serde(default)]
    pub nsfw: bool,
    pub file: String,
    #[serde(default)]
    pub sha256: String,
}

fn fetch_index(repo: &str) -> Result<(String, Vec<IndexEntry>)> {
    if repo.is_empty() {
        return Err(String::from("还没有设置源仓库地址"));
    }
    if !repo.starts_with("http") {
        return Err(String::from("源仓库地址要以 http 开头"));
    }
    let url = index_url(repo);
    let res = net::ok_or_err(http::fetch(&Request::get(&url)), &url)?;
    let v: Value = serde_json::from_slice(&res.body).map_err(|_| net::parse_error("源仓库 index.json", &url, &res.text()))?;
    let list = v.get("sources").cloned().unwrap_or(v);
    let entries: Vec<IndexEntry> = serde_json::from_value(list).map_err(|e| format!("源仓库 index.json 格式错误：{e}"))?;
    Ok((url, entries.into_iter().filter(|e| valid_id(&e.id) && !e.file.is_empty()).collect()))
}

/// The repository's sources with what is installed, for the UI.
pub fn available() -> Result<Value> {
    let (_, entries) = fetch_index(&repo())?;
    let r = REGISTRY.lock();
    Ok(Value::Array(
        entries
            .iter()
            .map(|e| {
                let inst = r.plugins.iter().find(|p| p.info.id == e.id).map(|p| p.info.version.clone());
                json!({ "id": e.id, "name": if e.name.is_empty() { &e.id } else { &e.name }, "version": e.version,
                        "nsfw": e.nsfw, "installed": inst })
            })
            .collect(),
    ))
}

fn sha256_hex(b: &[u8]) -> String {
    use sha2::{Digest, Sha256};
    let h = Sha256::digest(b);
    let mut s = String::with_capacity(64);
    for x in h.iter() {
        s.push_str(&format!("{x:02x}"));
    }
    s
}

/// Validates a module and saves it as `<data>/plugins/<id>.wasm`. Returns its info.
pub fn install_bytes(bytes: &[u8]) -> Result<Info> {
    let p = Plugin::load(bytes)?;
    let _ = storage::make_dirs(&dir());
    let path = format!("{}/{}.wasm", dir(), p.info.id);
    if !storage::write_file(&path, bytes) {
        return Err(format!("无法写入 {path}"));
    }
    let info = p.info.clone();
    load_all();
    Ok(info)
}

/// Downloads source `id` from the repository and installs (or updates) it.
pub fn install(id: &str) -> Result<Info> {
    let (index, entries) = fetch_index(&repo())?;
    let e = entries.into_iter().find(|e| e.id == id).ok_or_else(|| format!("源仓库里没有 {id}"))?;
    let url = http::url_resolve(&index, &e.file);
    let res = net::ok_or_err(http::fetch(&Request::get(&url)), &url)?;
    if !e.sha256.is_empty() && !sha256_hex(&res.body).eq_ignore_ascii_case(e.sha256.trim()) {
        return Err(format!("{id} 的 SHA-256 校验失败，没有安装"));
    }
    let info = install_bytes(&res.body)?;
    if info.id != id {
        let _ = host::unlink(&format!("{}/{}.wasm", dir(), info.id));
        load_all();
        return Err(format!("下载的插件 id 是 {}，不是 {id}", info.id));
    }
    Ok(info)
}

pub fn uninstall(id: &str) -> Result<()> {
    let mut removed = false;
    for (n, d) in host::list_dir(&dir()).unwrap_or_default() {
        if d || !n.ends_with(".wasm") {
            continue;
        }
        let path = format!("{}/{n}", dir());
        let is_it = n == format!("{id}.wasm") || storage::read_file(&path).and_then(|b| Plugin::load(&b).ok()).map_or(false, |p| p.info.id == id);
        if is_it {
            removed |= host::unlink(&path);
        }
    }
    load_all();
    if removed { Ok(()) } else { Err(format!("没有安装这个源：{id}")) }
}
