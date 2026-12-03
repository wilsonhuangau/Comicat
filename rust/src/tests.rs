//! Offline tests. Network tests talk to a tiny HTTP server on 127.0.0.1 (see `testkit`). No
//! source is built into the core, so they install the demo source plugin from `plugins/demo`
//! (prebuilt into `tests/plugins/` by `plugins/build.sh`), which speaks a made-up API that
//! `demo_router` serves. Run with `cargo test` in rust/.

use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant};

use serde_json::{json, Value};

use crate::testkit::*;
use crate::*;

const DEMO: &[u8] = include_bytes!("../tests/plugins/demo.wasm");
const DEMO18: &[u8] = include_bytes!("../tests/plugins/demo18.wasm");

/// The demo site: manga m1 (6 chapters, c6 newest … c1) and m2, 3 pages per chapter.
fn demo_router() -> impl Fn(&Req) -> Resp + Send + Sync + 'static {
    move |r| {
        let base = format!("http://{}", r.header("host"));
        let item = |id: &str, title: &str| json!({"id": id, "title": title, "cover": format!("/c/{id}.jpg"), "author": "作者"});
        match r.path.as_str() {
            "/api/session" => Resp::json(&json!({})).header("Set-Cookie", "sid=abc; Path=/"),
            "/api/list" => {
                let page: u32 = r.qp("page").and_then(|p| p.parse().ok()).unwrap_or(1);
                Resp::json(&json!({"items": [item("m1", "葬送的芙莉莲"), item("m2", "别的漫画")], "has_next": page < 2}))
            }
            "/api/search" => {
                if r.cookie("sid").is_none() {
                    return Resp::new(403, "no session");
                }
                Resp::json(&json!({"items": [item("m1", "葬送的芙莉莲")], "has_next": false}))
            }
            "/manga/m1.html" | "/manga/m2.html" => {
                let (title, n) = if r.path.contains("m1") { ("葬送的芙莉莲", 6) } else { ("别的漫画", 1) };
                let chapters: String = (1..=n)
                    .rev()
                    .map(|i| format!("<li><a href='/chapter/c{i}' data-n='{i}' data-date='2026-01-0{i}'>第{i}话</a></li>"))
                    .collect();
                Resp::ok(format!(
                    "<html><head><meta charset='gb2312'></head><body><h1 class='title big'>{title}</h1><img class='cover' src='/c/x.jpg'>\
                     <p class='author'> 山田 </p><p class='genre'>奇幻</p><div class='intro'>简介 <b>文字</b></div>\
                     <span class='status'>连载中</span><ul id='chapters'>{chapters}</ul></body></html>"
                ))
                .header("Content-Type", "text/html; charset=utf-8")
            }
            p if p.starts_with("/api/chapter/") => {
                let id = &p["/api/chapter/".len()..];
                if id == "missing" {
                    return Resp::not_found();
                }
                Resp::json(&json!({"pages": (1..=3).map(|i| format!("{base}/img/{id}/{i}.jpg")).collect::<Vec<_>>()}))
            }
            p if p.starts_with("/img/") || p.starts_with("/c/") => Resp::ok(jpeg(2000)),
            _ => Resp::not_found(),
        }
    }
}

/// Installs the demo plugin and points it at `s`.
fn use_demo(s: &Server) {
    install_plugin(DEMO);
    plugin_setting("demo", "base", &s.base);
}

/// The demo site with slow, counted, range-capable images.
fn dl_router(delay_ms: u64, concurrent: Arc<AtomicUsize>, max_seen: Arc<AtomicUsize>) -> impl Fn(&Req) -> Resp + Send + Sync + 'static {
    let demo = demo_router();
    move |r| {
        if !r.path.starts_with("/img/") {
            return demo(r);
        }
        let now = concurrent.fetch_add(1, Ordering::SeqCst) + 1;
        max_seen.fetch_max(now, Ordering::SeqCst);
        std::thread::sleep(Duration::from_millis(delay_ms));
        concurrent.fetch_sub(1, Ordering::SeqCst);
        let full = jpeg(2000);
        if let Some(rg) = r.headers.get("range") {
            let start: usize = rg.trim_start_matches("bytes=").trim_end_matches('-').parse().unwrap();
            return Resp::new(206, full[start..].to_vec()).header("Content-Range", &format!("bytes {start}-{}/{}", full.len() - 1, full.len()));
        }
        Resp::ok(full)
    }
}

fn sha256(b: &[u8]) -> String {
    use sha2::{Digest, Sha256};
    Sha256::digest(b).iter().map(|x| format!("{x:02x}")).collect()
}

// ---------- plugins -------------------------------------------------------------------------

#[test]
fn plugins_install_from_repository_settings_and_uninstall() {
    let t = setup("plugins");
    let s = serve(|r| match r.path.as_str() {
        "/repo/index.json" => Resp::json(&json!({"name": "测试仓库", "sources": [
            {"id": "demo", "name": "示例源", "version": "1.0.0", "file": "demo.wasm", "sha256": sha256(DEMO)},
            {"id": "demo18", "name": "示例源 18+", "version": "1.0.0", "nsfw": true, "file": "files/demo18.wasm", "sha256": "00"},
            {"id": "Bad Id", "file": "x.wasm"}
        ]})),
        "/repo/demo.wasm" => Resp::ok(DEMO.to_vec()),
        "/repo/files/demo18.wasm" => Resp::ok(DEMO18.to_vec()),
        _ => Resp::not_found(),
    });
    assert!(request(json!({"cmd": "plugin_available"})).unwrap_err().contains("还没有设置源仓库地址"));
    call(json!({"cmd": "plugin_repo_set", "url": format!("{}/repo/", s.base)})).unwrap();
    assert_eq!(call(json!({"cmd": "plugin_repo"})).unwrap()["url"], format!("{}/repo/", s.base));
    let a = request(json!({"cmd": "plugin_available"})).unwrap();
    assert_eq!(a.as_array().unwrap().len(), 2, "entries with a bad id are dropped: {a}");
    assert_eq!(a[0]["installed"], Value::Null);

    let info = request(json!({"cmd": "plugin_install", "id": "demo"})).unwrap();
    assert_eq!((info["id"].as_str().unwrap(), info["version"].as_str().unwrap()), ("demo", "1.0.0"));
    assert!(std::path::Path::new(&format!("{}/plugins/demo.wasm", t.dir)).exists());
    assert_eq!(request(json!({"cmd": "plugin_available"})).unwrap()[0]["installed"], "1.0.0");
    let e = request(json!({"cmd": "plugin_install", "id": "demo18"})).unwrap_err();
    assert!(e.contains("SHA-256"), "{e}");
    assert!(request(json!({"cmd": "plugin_install", "id": "nope"})).unwrap_err().contains("源仓库里没有"));
    let inst = call(json!({"cmd": "plugin_installed"})).unwrap();
    assert_eq!(inst["plugins"].as_array().unwrap().len(), 1);
    assert_eq!(inst["plugins"][0]["has_settings"], true);

    // Settings: defaults, then a saved value that survives a restart.
    let st = call(json!({"cmd": "plugin_settings", "id": "demo"})).unwrap();
    assert_eq!(st[0]["key"], "base");
    assert_eq!(st[0]["value"], st[0]["default"]);
    plugin_setting("demo", "base", "http://10.0.0.9:1");
    restart(&t);
    assert_eq!(call(json!({"cmd": "plugin_settings", "id": "demo"})).unwrap()[0]["value"], "http://10.0.0.9:1");
    assert_eq!(call(json!({"cmd": "sources"})).unwrap()[0]["id"], "demo", "installed plugins load at start");

    // A file that is not a plugin is reported, not loaded.
    std::fs::write(format!("{}/plugins/broken.wasm", t.dir), b"not wasm").unwrap();
    let r = call(json!({"cmd": "plugin_reload"})).unwrap();
    assert_eq!(r["plugins"].as_array().unwrap().len(), 1);
    assert_eq!(r["errors"][0]["file"], "broken.wasm");
    assert!(r["errors"][0]["error"].as_str().unwrap().contains("WebAssembly"), "{r}");
    std::fs::remove_file(format!("{}/plugins/broken.wasm", t.dir)).unwrap();

    call(json!({"cmd": "plugin_uninstall", "id": "demo"})).unwrap();
    assert!(call(json!({"cmd": "sources"})).unwrap().as_array().unwrap().is_empty());
    assert!(call(json!({"cmd": "plugin_uninstall", "id": "demo"})).unwrap_err().contains("没有安装"));
    // Plain-copied files load too.
    std::fs::write(format!("{}/plugins/anything.wasm", t.dir), DEMO18).unwrap();
    assert_eq!(call(json!({"cmd": "plugin_reload"})).unwrap()["plugins"][0]["id"], "demo18");
}

#[test]
fn plugin_runs_http_xpath_settings_and_cookies_through_the_host() {
    let _t = setup("plugin_host");
    let s = serve(demo_router());
    use_demo(&s);
    let p = request(json!({"cmd": "popular", "source": "demo", "page": 1})).unwrap();
    assert_eq!(p["has_next"], true);
    assert_eq!(p["items"][0]["cover"], format!("{}/c/m1.jpg", s.base));
    assert_eq!(s.requests()[0].header("user-agent"), "Comicat-Demo/1.0");

    // Search needs the session cookie: fetched once, then sent from the jar.
    for _ in 0..2 {
        let r = request(json!({"cmd": "search", "source": "demo", "query": "芙莉莲", "page": 1})).unwrap();
        assert_eq!(r["items"][0]["title"], "葬送的芙莉莲");
    }
    assert_eq!(s.hits("/api/session"), 1);
    let filtered = request(json!({"cmd": "search", "source": "demo", "query": "", "filters": {"sort": "latest"}, "page": 1})).unwrap();
    assert_eq!(filtered["items"].as_array().unwrap().len(), 2);
    assert!(s.requests().iter().any(|r| r.path == "/api/list" && r.qp("sort").as_deref() == Some("latest")));

    // Details: HTML parsed by the host's libxml2 (the stale gb2312 meta is ignored).
    let d = request(json!({"cmd": "details", "source": "demo", "url": "/manga/m1.html"})).unwrap();
    let det = &d["details"];
    assert_eq!((det["title"].as_str().unwrap(), det["author"].as_str().unwrap(), det["status"].as_str().unwrap()), ("葬送的芙莉莲", "山田", "ongoing"));
    assert_eq!(det["description"], "简介 文字");
    assert_eq!(det["cover"], format!("{}/c/x.jpg", s.base));
    let ch = d["chapters"].as_array().unwrap();
    assert_eq!(ch.len(), 6);
    assert_eq!((ch[0]["url"].as_str().unwrap(), ch[0]["number"].as_f64().unwrap()), ("/chapter/c6", 6.0));
    assert_eq!(ch[5]["date"], util::parse_ymd("2026-01-01").unwrap());
    plugin_setting("demo", "hide_keywords", "第3话，第9话");
    let d = request(json!({"cmd": "details", "source": "demo", "url": "/manga/m1.html"})).unwrap();
    assert_eq!(d["chapters"].as_array().unwrap().len(), 5, "a setting the plugin reads");

    // Pages, and the image headers the plugin asks for.
    let pg = request(json!({"cmd": "pages", "source": "demo", "chapter_url": "/chapter/c2"})).unwrap();
    assert_eq!(pg["pages"].as_array().unwrap().len(), 3);
    let url = pg["pages"][0]["url"].as_str().unwrap().to_string();
    request(json!({"cmd": "image", "source": "demo", "url": url})).unwrap();
    let img = s.requests().into_iter().find(|r| r.path == "/img/c2/1.jpg").unwrap();
    assert_eq!(img.header("referer"), format!("{}/", s.base));
    let e = request(json!({"cmd": "pages", "source": "demo", "chapter_url": "/chapter/missing"})).unwrap_err();
    assert!(e.contains("HTTP 404"), "{e}");

    // Calls overlap: several instances of one plugin run at once.
    let ids: Vec<u64> = (0..6).map(|_| ffi::request(Ok(json!({"cmd": "details", "source": "demo", "url": "/manga/m2.html"})))).collect();
    for id in ids {
        let start = Instant::now();
        let r = loop {
            if let Some(r) = ffi::poll(id) {
                break r;
            }
            assert!(start.elapsed() < Duration::from_secs(30));
            std::thread::sleep(Duration::from_millis(5));
        };
        assert!(r.contains("别的漫画"), "{r}");
    }
}

#[test]
fn rate_limiter_spaces_requests_per_host() {
    let _t = setup("ratelimit");
    ratelimit::set_scale_pct(100);
    let rate = ratelimit::Rate { permits: 2, period_ms: 200 };
    let start = Instant::now();
    for _ in 0..5 {
        ratelimit::acquire("rl-a.test", rate);
    }
    let took = start.elapsed();
    // 2 immediately, 2 after 200 ms, the fifth after 400 ms.
    assert!(took >= Duration::from_millis(380), "{took:?}");
    assert!(took < Duration::from_millis(1500), "{took:?}");
    // Another host has its own window.
    let start = Instant::now();
    ratelimit::acquire("rl-b.test", rate);
    ratelimit::acquire("rl-b.test", rate);
    assert!(start.elapsed() < Duration::from_millis(100));
    ratelimit::set_scale_pct(5);
}

// ---------- image cache -----------------------------------------------------------------------

#[test]
fn image_cache_hit_miss_and_errors() {
    let t = setup("cache");
    install_plugin(DEMO);
    let body = jpeg(3000);
    let b2 = body.clone();
    let s = serve(move |r| match r.path.as_str() {
        "/a.jpg" => Resp::ok(b2.clone()),
        "/page.html" => Resp::ok("<html>blocked by WAF</html>"),
        "/err.jpg" => Resp::new(503, "busy"),
        _ => Resp::not_found(),
    });
    let url = format!("{}/a.jpg", s.base);
    let r1 = request(json!({"cmd": "image", "source": "demo", "url": url})).unwrap();
    let path = r1["path"].as_str().unwrap().to_string();
    assert!(path.starts_with(&format!("{}/cache/img/", t.dir)) && path.ends_with(".jpg"), "{path}");
    assert!(path.contains(&util::fnv1a(&url)));
    assert_eq!(std::fs::read(&path).unwrap(), body);
    assert!(!std::path::Path::new(&format!("{path}.part")).exists());
    assert_eq!(s.hits("/a.jpg"), 1);

    // A hit answers at once from disk and refreshes the file's mtime.
    let old = host::unix_secs() - 3600;
    host::utime(&path, old);
    let r2 = request(json!({"cmd": "image", "source": "demo", "url": url})).unwrap();
    assert_eq!(r2["path"].as_str().unwrap(), path);
    assert_eq!(s.hits("/a.jpg"), 1, "cache hit: no second download");
    assert!(host::stat(&path).unwrap().mtime > old + 3000, "a hit marks the file as recently used");

    // file:// URLs return their local path without any request.
    let r3 = request(json!({"cmd": "image", "source": "demo", "url": "file:///tmp/x/0001.jpg"})).unwrap();
    assert_eq!(r3["path"], "/tmp/x/0001.jpg");

    // Not an image / server errors: readable messages, nothing left behind.
    let e = request(json!({"cmd": "image", "source": "demo", "url": format!("{}/page.html", s.base)})).unwrap_err();
    assert!(e.contains("不是图片"), "{e}");
    let e = request(json!({"cmd": "image", "source": "demo", "url": format!("{}/err.jpg", s.base)})).unwrap_err();
    assert!(e.contains("HTTP 503") && e.contains("暂时无法访问"), "{e}");
    let e = request(json!({"cmd": "image", "source": "demo", "url": format!("{}/nope.jpg", s.base)})).unwrap_err();
    assert!(e.contains("HTTP 404"), "{e}");
    let left: Vec<String> =
        std::fs::read_dir(format!("{}/cache/img", t.dir)).unwrap().flatten().map(|e| e.file_name().to_string_lossy().to_string()).collect();
    assert_eq!(left.len(), 1, "{left:?}");

    // Sizes, clear.
    let sz = call(json!({"cmd": "cache_size"})).unwrap();
    assert_eq!(sz["bytes"], body.len());
    let c = call(json!({"cmd": "cache_clear"})).unwrap();
    assert_eq!(c["freed_bytes"], body.len());
    assert_eq!(call(json!({"cmd": "cache_size"})).unwrap()["bytes"], 0);
}

#[test]
fn image_cache_evicts_least_recently_used() {
    let t = setup("cache_evict");
    install_plugin(DEMO);
    let s = serve(move |r| if r.path.starts_with("/img") { Resp::ok(jpeg(1000)) } else { Resp::not_found() });
    let mut paths = Vec::new();
    for i in 0..4 {
        let r = request(json!({"cmd": "image", "source": "demo", "url": format!("{}/img{i}.jpg", s.base)})).unwrap();
        paths.push(r["path"].as_str().unwrap().to_string());
    }
    // Ages: img0 oldest ... img3 newest, except img0 was used just now (a cache hit).
    let now = host::unix_secs();
    for (i, p) in paths.iter().enumerate() {
        host::utime(p, now - 1000 + i as i64 * 100);
    }
    host::utime(&paths[0], now);
    assert_eq!(cache::size(), 4 * 1004);

    cache::set_limit(3500); // above the limit: evict oldest first until under 80% (2800)
    let freed = cache::evict();
    assert_eq!(freed, 2 * 1004);
    assert!(std::path::Path::new(&paths[0]).exists(), "the recently used file stays");
    assert!(!std::path::Path::new(&paths[1]).exists());
    assert!(!std::path::Path::new(&paths[2]).exists());
    assert!(std::path::Path::new(&paths[3]).exists());
    assert_eq!(cache::evict(), 0, "under the limit: nothing to do");
    // A fresh start also checks the limit.
    cache::set_limit(1500);
    restart(&t);
    wait_for("startup eviction", 5, || cache::size() <= 1500);
}

// ---------- downloads ------------------------------------------------------------------------

fn dl_state(id: &str) -> Option<Value> {
    call(json!({"cmd": "download_list"})).unwrap().as_array().unwrap().iter().find(|d| d["id"] == id).cloned()
}

#[test]
fn downloads_run_and_serve_offline() {
    let t = setup("downloads");
    let conc = Arc::new(AtomicUsize::new(0));
    let max_seen = Arc::new(AtomicUsize::new(0));
    let s = serve(dl_router(60, conc.clone(), max_seen.clone()));
    use_demo(&s);
    let manga = json!({"url": "/manga/m1.html", "title": "葬送的芙莉莲", "cover": "http://x/c.jpg"});
    let q = request(json!({"cmd": "download_enqueue", "source": "demo", "manga": manga,
        "chapters": [{"url": "/chapter/c1", "name": "第1话"}, {"url": "/chapter/c2", "name": "第2话"}]}))
    .unwrap();
    assert_eq!(q["queued"], 2);
    // Enqueueing a chapter that is already queued or running queues nothing new.
    let again = request(json!({"cmd": "download_enqueue", "source": "demo", "manga": manga,
        "chapters": [{"url": "/chapter/c1", "name": "第1话"}]}))
    .unwrap();
    assert_eq!(again["queued"], 0);

    wait_for("both chapters", 30, || {
        call(json!({"cmd": "download_list"})).unwrap().as_array().unwrap().iter().all(|d| d["state"] == "done")
    });
    let list = call(json!({"cmd": "download_list"})).unwrap();
    let list = list.as_array().unwrap();
    assert_eq!(list.len(), 2);
    for d in list {
        assert_eq!((d["done"].as_u64(), d["total"].as_u64()), (Some(3), Some(3)));
        assert_eq!(d["manga_title"], "葬送的芙莉莲");
    }
    let m = max_seen.load(Ordering::SeqCst);
    assert!(m <= 6, "at most 3 images per chapter, 2 chapters at a time: {m}");
    assert!(m >= 2, "images are fetched in parallel: {m}");

    // Layout: downloads/<source>/<fnv(manga)>/<fnv(chapter)>/NNNN.<ext> + meta.json.
    let dir = format!(
        "{}/downloads/demo/{}/{}",
        t.dir,
        util::fnv1a("/manga/m1.html"),
        util::fnv1a("/chapter/c1")
    );
    for f in ["0001.jpg", "0002.jpg", "0003.jpg", "meta.json"] {
        assert!(std::path::Path::new(&format!("{dir}/{f}")).exists(), "{f}");
    }
    let meta: Value = serde_json::from_str(&std::fs::read_to_string(format!("{dir}/meta.json")).unwrap()).unwrap();
    assert_eq!(meta["page_count"], 3);
    assert_eq!(meta["manga"]["title"], "葬送的芙莉莲");
    assert_eq!(meta["chapter"]["name"], "第1话");

    // Opening a downloaded chapter makes no network call and returns file:// pages.
    s.clear();
    let pg = request(json!({"cmd": "pages", "source": "demo", "chapter_url": "/chapter/c1"})).unwrap();
    assert_eq!(pg["offline"], true);
    let p0 = pg["pages"][0]["url"].as_str().unwrap();
    assert_eq!(p0, format!("file://{dir}/0001.jpg"));
    assert!(s.paths().is_empty());
    let local = request(json!({"cmd": "image", "source": "demo", "url": p0})).unwrap();
    assert_eq!(local["path"], format!("{dir}/0001.jpg"));
    // details lists the downloaded chapters.
    let d = request(json!({"cmd": "details", "source": "demo", "url": "/manga/m1.html"})).unwrap();
    let mut dl: Vec<&str> = d["downloaded"].as_array().unwrap().iter().map(|u| u.as_str().unwrap()).collect();
    dl.sort();
    assert_eq!(dl, ["/chapter/c1", "/chapter/c2"]);

    // Delete removes record and files.
    let id = list[0]["id"].as_str().unwrap().to_string();
    call(json!({"cmd": "download_delete", "id": id})).unwrap();
    assert!(dl_state(&id).is_none());
    let gone = (1..=2).any(|i| !std::path::Path::new(&format!("{dir}/000{i}.jpg")).exists());
    assert!(gone, "files of the deleted download are removed (one of the two chapters)");
}

#[test]
fn downloads_resume_after_restart_without_refetching() {
    let t = setup("downloads_resume");
    let conc = Arc::new(AtomicUsize::new(0));
    let max_seen = Arc::new(AtomicUsize::new(0));
    let s = serve(dl_router(0, conc, max_seen));
    use_demo(&s);

    // State left by a crash: chapter 1 had its page list saved, page 1 finished, page 2 half
    // written (.part), and the record still says "running".
    let cu = "/chapter/c1";
    let mu = "/manga/m1.html";
    let dir = format!("{}/downloads/demo/{}/{}", t.dir, util::fnv1a(mu), util::fnv1a(cu));
    std::fs::create_dir_all(&dir).unwrap();
    let urls: Vec<String> = (1..=3).map(|i| format!("{}/img/c1/{i}.jpg", s.base)).collect();
    std::fs::write(
        format!("{dir}/meta.json"),
        json!({"source": "demo", "manga": {"url": mu, "title": "T", "cover": ""}, "chapter": {"url": cu, "name": "第1话"},
               "page_count": 3, "pages": urls, "complete": false})
        .to_string(),
    )
    .unwrap();
    std::fs::write(format!("{dir}/0001.jpg"), jpeg(2000)).unwrap();
    std::fs::write(format!("{dir}/0002.jpg.part"), &jpeg(2000)[..800]).unwrap();
    let id = util::fnv1a(&format!("demo|{cu}"));
    std::fs::write(
        format!("{}/downloads.json", t.dir),
        json!([{"id": id, "source": "demo", "manga_url": mu, "manga_title": "T", "manga_cover": "", "chapter_url": cu,
                "chapter_name": "第1话", "state": "running", "done": 1, "total": 3}])
        .to_string(),
    )
    .unwrap();

    restart(&t); // the app starts: the unfinished download continues by itself
    wait_for("resumed download", 30, || dl_state(&id).map(|d| d["state"] == "done").unwrap_or(false));
    let reqs = s.requests();
    assert!(!reqs.iter().any(|r| r.path == "/api/chapter/c1"), "the saved page list is reused");
    assert!(!reqs.iter().any(|r| r.path == "/img/c1/1.jpg"), "a finished image is not fetched again");
    let part_req = reqs.iter().find(|r| r.path == "/img/c1/2.jpg").unwrap();
    assert_eq!(part_req.header("range"), "bytes=800-", "the half-written file is continued");
    assert!(reqs.iter().any(|r| r.path == "/img/c1/3.jpg"));
    for f in ["0001.jpg", "0002.jpg", "0003.jpg"] {
        assert_eq!(std::fs::metadata(format!("{dir}/{f}")).unwrap().len(), 2004, "{f}");
    }
}

#[test]
fn downloads_pause_resume_and_errors() {
    let _t = setup("downloads_pause");
    let conc = Arc::new(AtomicUsize::new(0));
    let max_seen = Arc::new(AtomicUsize::new(0));
    let s = serve(dl_router(250, conc.clone(), max_seen));
    use_demo(&s);
    let manga = json!({"url": "/manga/m1.html", "title": "T", "cover": ""});
    request(json!({"cmd": "download_enqueue", "source": "demo", "manga": manga,
        "chapters": [{"url": "/chapter/c1", "name": "第1话"}]}))
    .unwrap();
    let id = util::fnv1a("demo|/chapter/c1");
    wait_for("running", 10, || dl_state(&id).map(|d| d["state"] == "running" && d["total"] == 3).unwrap_or(false));
    call(json!({"cmd": "download_pause", "id": id})).unwrap();
    assert_eq!(dl_state(&id).unwrap()["state"], "paused");
    wait_for("workers idle", 10, || conc.load(Ordering::SeqCst) == 0);
    std::thread::sleep(Duration::from_millis(400));
    assert_eq!(dl_state(&id).unwrap()["state"], "paused", "stays paused");
    call(json!({"cmd": "download_resume", "id": id})).unwrap();
    wait_for("done after resume", 30, || dl_state(&id).map(|d| d["state"] == "done").unwrap_or(false));

    // A chapter whose pages cannot be listed ends in "error" with a readable message, and can
    // be retried.
    request(json!({"cmd": "download_enqueue", "source": "demo", "manga": manga,
        "chapters": [{"url": "/chapter/missing", "name": "坏章节"}]}))
    .unwrap();
    let bad = util::fnv1a("demo|/chapter/missing");
    wait_for("error state", 10, || dl_state(&bad).map(|d| d["state"] == "error").unwrap_or(false));
    assert!(dl_state(&bad).unwrap()["error"].as_str().unwrap().contains("HTTP 404"));
    call(json!({"cmd": "download_resume", "id": bad})).unwrap();
    wait_for("error again", 10, || dl_state(&bad).map(|d| d["state"] == "error").unwrap_or(false));
}

#[test]
fn downloads_delete_manga_stops_running_and_removes_files() {
    let t = setup("downloads_delete_manga");
    let conc = Arc::new(AtomicUsize::new(0));
    let max_seen = Arc::new(AtomicUsize::new(0));
    let s = serve(dl_router(250, conc.clone(), max_seen));
    use_demo(&s);
    let mu = "/manga/m1.html";
    let manga = json!({"url": mu, "title": "T", "cover": ""});
    let other = json!({"url": "/manga/other.html", "title": "O", "cover": ""});
    let cu = |n: u32| format!("/chapter/c{n}");
    // Four chapters: two get running (2 at a time), two stay queued; plus one of another manga.
    let chapters: Vec<Value> = (1..=4).map(|n| json!({"url": cu(n), "name": format!("第{n}话")})).collect();
    request(json!({"cmd": "download_enqueue", "source": "demo", "manga": manga, "chapters": chapters})).unwrap();
    request(json!({"cmd": "download_enqueue", "source": "demo", "manga": other,
        "chapters": [{"url": "/chapter/x1", "name": "别的"}]}))
    .unwrap();
    let id1 = util::fnv1a(&format!("demo|{}", cu(1)));
    let id4 = util::fnv1a(&format!("demo|{}", cu(4)));
    wait_for("a running chapter", 10, || dl_state(&id1).map(|d| d["state"] == "running" && d["total"] == 3).unwrap_or(false));
    assert_eq!(dl_state(&id4).unwrap()["state"], "queued");

    let r = call(json!({"cmd": "download_delete_manga", "source": "demo", "manga_url": mu})).unwrap();
    assert_eq!(r["deleted"], 4);
    let list = call(json!({"cmd": "download_list"})).unwrap();
    assert!(list.as_array().unwrap().iter().all(|d| d["manga_url"] != mu), "every record of the manga is gone");
    let manga_dir = format!("{}/downloads/demo/{}", t.dir, util::fnv1a(mu));
    assert!(!std::path::Path::new(&manga_dir).exists(), "the manga folder is removed");
    let saved = std::fs::read_to_string(format!("{}/downloads.json", t.dir)).unwrap();
    assert!(!saved.contains(&cu(1)) && !saved.contains(&cu(4)), "downloads.json is persisted");
    assert!(saved.contains("/chapter/x1"), "other manga are untouched");
    wait_for("workers idle", 10, || conc.load(Ordering::SeqCst) == 0);
    std::thread::sleep(Duration::from_millis(600));
    assert!(!std::path::Path::new(&manga_dir).exists(), "nothing is written after the delete (queued ones never start)");
    let d = request(json!({"cmd": "details", "source": "demo", "url": mu})).unwrap();
    assert_eq!(d["downloaded"], json!([]));
    // Deleting again is a no-op.
    let r = call(json!({"cmd": "download_delete_manga", "source": "demo", "manga_url": mu})).unwrap();
    assert_eq!(r["deleted"], 0);
}

// ---------- stores ---------------------------------------------------------------------------

#[test]
fn stores_round_trip_through_disk() {
    let t = setup("stores");
    let m = json!({"source": "demo", "url": "/manga/1.html", "title": "甲", "cover": "http://c/1.jpg"});
    assert_eq!(call(json!({"cmd": "library_contains", "source": "demo", "url": "/manga/1.html"})).unwrap(), false);
    let l = call(json!({"cmd": "library_add", "manga": m})).unwrap();
    assert_eq!(l.as_array().unwrap().len(), 1);
    assert!(l[0]["added_at"].as_i64().unwrap() > 1_700_000_000);
    assert_eq!(l[0]["last_chapter_count"], 0);
    call(json!({"cmd": "library_add", "source": "demo18", "url": "/manga/2.html", "title": "乙"})).unwrap(); // flat form
    call(json!({"cmd": "library_add", "manga": m})).unwrap(); // adding twice keeps one entry
    assert_eq!(call(json!({"cmd": "library_list"})).unwrap().as_array().unwrap().len(), 2);

    for i in 0..3 {
        call(json!({"cmd": "history_save", "entry": {"source": "demo", "url": format!("/manga/{i}.html"), "title": format!("T{i}"), "cover": "",
            "chapter_url": "/p/1/2.html", "chapter_name": "第2话", "page": i}}))
        .unwrap();
    }
    let h = call(json!({"cmd": "history_save", "entry": {"source": "demo", "url": "/manga/0.html", "title": "T0", "cover": "",
        "chapter_url": "/p/1/9.html", "chapter_name": "第9话", "page": 7}}))
    .unwrap();
    let h = h.as_array().unwrap();
    assert_eq!(h.len(), 3, "the same manga replaces its entry");
    assert_eq!(h[0]["url"], "/manga/0.html"); // newest first
    assert_eq!(h[0]["page"], 7);
    assert!(h[0]["updated_at"].as_i64().unwrap() > 0);

    call(json!({"cmd": "mark_read", "source": "demo", "manga_url": "/manga/1.html", "chapter_urls": ["/p/1/1.html", "/p/1/2.html"], "read": true})).unwrap();
    call(json!({"cmd": "mark_read", "source": "demo", "manga_url": "/manga/1.html", "chapter_urls": ["/p/1/1.html"], "read": false})).unwrap();

    let st = call(json!({"cmd": "settings_get"})).unwrap();
    assert_eq!(st["reader_mode"], "paged_rtl");
    assert_eq!(st["show_nsfw"], false);
    assert_eq!(st["reader_rotation"], 0);
    assert_eq!(st["disabled_sources"], json!([]));
    let st = call(json!({"cmd": "settings_set", "settings": {"reader_mode": "webtoon", "split_wide": true, "reader_rotation": 90, "unknown_key": 1}})).unwrap();
    assert_eq!(st["reader_mode"], "webtoon");
    assert_eq!(st["reader_rotation"], 90);
    assert!(st.get("unknown_key").is_none());
    assert_eq!(st["crop_borders"], false, "untouched keys keep their values");
    assert!(call(json!({"cmd": "settings_set", "settings": {"reader_mode": 5}})).unwrap_err().contains("设置"));

    // Everything survives a restart.
    restart(&t);
    assert_eq!(call(json!({"cmd": "library_list"})).unwrap().as_array().unwrap().len(), 2);
    assert!(call(json!({"cmd": "library_contains", "source": "demo", "url": "/manga/1.html"})).unwrap().as_bool().unwrap());
    assert_eq!(call(json!({"cmd": "history_list"})).unwrap().as_array().unwrap().len(), 3);
    let st = call(json!({"cmd": "settings_get"})).unwrap();
    assert_eq!((st["reader_mode"].as_str().unwrap(), st["split_wide"].as_bool().unwrap()), ("webtoon", true));
    assert_eq!(st["reader_rotation"], 90);
    for f in ["library.json", "history.json", "read.json", "settings.json"] {
        assert!(std::path::Path::new(&format!("{}/{f}", t.dir)).exists(), "{f}");
        assert!(!std::path::Path::new(&format!("{}/{f}.tmp", t.dir)).exists());
    }
    let read: Value = serde_json::from_str(&std::fs::read_to_string(format!("{}/read.json", t.dir)).unwrap()).unwrap();
    assert_eq!(read["demo|/manga/1.html"], json!(["/p/1/2.html"]));

    let l = call(json!({"cmd": "library_remove", "source": "demo", "url": "/manga/1.html"})).unwrap();
    assert_eq!(l.as_array().unwrap().len(), 1);
    let h = call(json!({"cmd": "history_remove", "entry": {"source": "demo", "url": "/manga/0.html"}})).unwrap();
    assert_eq!(h.as_array().unwrap().len(), 2);
}

#[test]
fn history_is_capped_at_500() {
    let _t = setup("history_cap");
    for i in 0..510 {
        call(json!({"cmd": "history_save", "entry": {"source": "demo", "url": format!("/manga/{i}.html"), "title": "t", "chapter_url": "", "page": 0}})).unwrap();
    }
    let h = call(json!({"cmd": "history_list"})).unwrap();
    assert_eq!(h.as_array().unwrap().len(), 500);
    assert_eq!(h[0]["url"], "/manga/509.html");
}

// ---------- the C ABI ---------------------------------------------------------------------------

#[test]
fn abi_envelopes_sources_and_cancel() {
    let _t = setup("abi");
    let e = call(json!({"cmd": "no_such_command"})).unwrap_err();
    assert!(e.contains("未知命令"), "{e}");
    assert!(ffi::call(Err(String::from("命令不是有效的 JSON"))).contains("\"ok\":false"));
    let e = request(json!({"cmd": "popular", "source": "nope", "page": 1})).unwrap_err();
    assert!(e.contains("未知的源"), "{e}");
    let e = request(json!({"cmd": "popular"})).unwrap_err();
    assert!(e.contains("缺少参数"), "{e}");
    assert_eq!(call(json!({"cmd": "version"})).unwrap()["core"], "0.1.0");

    // No source is built in.
    let ids = |v: Value| -> Vec<String> { v.as_array().unwrap().iter().map(|s| s["id"].as_str().unwrap().to_string()).collect() };
    assert!(ids(call(json!({"cmd": "sources"})).unwrap()).is_empty());
    install_plugin(DEMO);
    install_plugin(DEMO18);
    // The 18+ one is hidden until show_nsfw is on.
    assert_eq!(ids(call(json!({"cmd": "sources"})).unwrap()), ["demo"]);
    settings(json!({"show_nsfw": true}));
    let srcs = call(json!({"cmd": "sources"})).unwrap();
    assert_eq!(ids(srcs.clone()), ["demo", "demo18"]);
    assert_eq!(srcs[1]["nsfw"], true);
    assert_eq!(srcs[1]["name"], "示例源 18+");
    assert_eq!(srcs[0]["filters"][0]["key"], "sort");
    assert_eq!(srcs[0]["filters"][0]["options"][0], json!(["popular", "热门"]));

    // A slow request is pending for a while; a cancelled id is forgotten.
    let s = serve(|_| {
        std::thread::sleep(Duration::from_millis(300));
        Resp::not_found()
    });
    use_demo(&s);
    let id = ffi::request(Ok(json!({"cmd": "popular", "source": "demo", "page": 1})));
    assert!(ffi::poll(id).is_none(), "pending");
    ffi::cancel(id);
    assert!(ffi::poll(id).unwrap().contains("\"ok\":false"));
    std::thread::sleep(Duration::from_millis(500));
}

#[test]
fn search_all_reports_each_source() {
    let _t = setup("search_all");
    let s = serve(demo_router());
    let down = serve(|_| Resp::new(500, "boom"));
    use_demo(&s);
    install_plugin(DEMO18);
    plugin_setting("demo18", "base", &down.base); // the 18+ one is down
    settings(json!({"show_nsfw": true}));
    let r = request(json!({"cmd": "search_all", "query": "芙莉莲"})).unwrap();
    let r = r.as_array().unwrap();
    assert_eq!(r.len(), 2);
    assert_eq!((r[0]["source"].as_str().unwrap(), r[0]["ok"].as_bool().unwrap()), ("demo", true));
    assert_eq!(r[0]["name"], "示例源");
    assert_eq!(r[0]["items"][0]["url"], "/manga/m1.html");
    assert_eq!(r[1]["ok"], false);
    assert!(r[1]["error"].as_str().unwrap().contains("源站暂时无法访问 (HTTP 500)"), "{}", r[1]);

    // Without show_nsfw the 18+ source is not searched; disabled sources are skipped.
    settings(json!({"show_nsfw": false}));
    assert_eq!(request(json!({"cmd": "search_all", "query": "芙莉莲"})).unwrap().as_array().unwrap().len(), 1);
    settings(json!({"disabled_sources": ["demo"]}));
    assert_eq!(request(json!({"cmd": "search_all", "query": "芙莉莲"})).unwrap().as_array().unwrap().len(), 0);
    assert_eq!(call(json!({"cmd": "sources"})).unwrap()[0]["enabled"], false);
    assert!(request(json!({"cmd": "search_all", "query": ""})).unwrap_err().contains("缺少参数"));
}

#[test]
fn library_refresh_counts_new_chapters() {
    let _t = setup("refresh");
    let s = serve(demo_router());
    use_demo(&s);
    let url = "/manga/m1.html";
    let add = |url: &str, count: u32| {
        call(json!({"cmd": "library_add", "manga": {"source": "demo", "url": url, "title": "t", "cover": "", "last_chapter_count": count}})).unwrap();
    };
    add(url, 2);
    add("/manga/gone.html", 0);
    let entry = |r: &Value, u: &str| r.as_array().unwrap().iter().find(|e| e["url"] == u).cloned().unwrap();
    let r = request(json!({"cmd": "library_refresh"})).unwrap();
    assert_eq!(r.as_array().unwrap().len(), 2);
    assert_eq!(entry(&r, url)["unwatched"], 0, "no history: no mark");
    let bad = entry(&r, "/manga/gone.html");
    assert!(bad["error"].as_str().unwrap().contains("HTTP 404"));
    let l = call(json!({"cmd": "library_list"})).unwrap();
    assert_eq!(entry(&l, url)["last_chapter_count"], 6);

    // Chapters are newest first; reading the 4th newest leaves 3 newer ones (same group).
    let d = request(json!({"cmd": "details", "source": "demo", "url": url})).unwrap();
    let ch = d["chapters"].as_array().unwrap().clone();
    let default_group: Vec<&Value> = ch.iter().filter(|c| c.get("group").is_none()).collect();
    let read = |c: &Value| {
        call(json!({"cmd": "history_save", "entry": {"source": "demo", "url": url, "title": "t", "chapter_url": c["url"], "chapter_name": c["name"], "page": 0}})).unwrap();
    };
    let idx = default_group.len().min(4) - 1;
    read(default_group[idx]);
    let u = call(json!({"cmd": "library_updates"})).unwrap();
    assert_eq!(entry(&u, url)["unwatched"], idx as u64, "opening the page does not clear it");
    read(default_group[0]);
    let u = call(json!({"cmd": "library_updates"})).unwrap();
    assert!(u.as_array().unwrap().is_empty(), "newest read: cleared");
}

#[test]
fn details_reports_history_and_read_marks() {
    let _t = setup("details_extras");
    let s = serve(demo_router());
    use_demo(&s);
    let url = "/manga/m1.html";
    call(json!({"cmd": "mark_read", "source": "demo", "manga_url": url, "chapter_urls": ["/chapter/c1"], "read": true})).unwrap();
    call(json!({"cmd": "history_save", "entry": {"source": "demo", "url": url, "title": "t", "cover": "", "chapter_url": "/chapter/c2", "chapter_name": "第2话", "page": 5}})).unwrap();
    let d = request(json!({"cmd": "details", "source": "demo", "url": url})).unwrap();
    assert_eq!(d["read"], json!(["/chapter/c1"]));
    assert_eq!(d["history"]["page"], 5);
    assert_eq!(d["downloaded"], json!([]));
}

// ---------- helpers ---------------------------------------------------------------------------

#[test]
fn util_helpers() {
    assert_eq!(util::parse_ymd("2024-01-05"), Some(1704412800));
    assert_eq!(util::parse_ymd("2026/11/22"), Some(1795305600));
    assert_eq!(util::parse_ymd("2026/11/22 10:00:00"), Some(1795305600));
    assert_eq!(util::parse_ymd("not-a-date"), None);
    assert_eq!(util::parse_ymd(""), None);
    assert_eq!(util::url_path("http://m.example.com/manga/17211.html?x=1#f"), "/manga/17211.html");
    assert_eq!(util::url_path("http://a.b"), "/");
    assert_eq!(util::url_host("http://127.0.0.1:8080/x"), "127.0.0.1:8080");
    assert_eq!(util::strip_origin("https://a.b/c?d"), "/c?d");
    assert_eq!(util::strip_origin("/c?d"), "/c?d");
    assert_eq!(util::collapse_ws("  a \n\t b\u{a0} c  "), "a b c");
    assert_eq!(util::snippet(&"字 ".repeat(500), 300).chars().count(), 300);
    assert_eq!(util::url_encode_segment("全部"), "%E5%85%A8%E9%83%A8");
    assert_eq!(plugin::index_url("https://github.com/o/r"), "https://raw.githubusercontent.com/o/r/main/index.json");
    assert_eq!(plugin::index_url("https://github.com/o/r/tree/dev/dist"), "https://raw.githubusercontent.com/o/r/dev/dist/index.json");
    assert_eq!(plugin::index_url("http://192.168.0.2:8000/repo/"), "http://192.168.0.2:8000/repo/index.json");
    assert_eq!(plugin::index_url("https://x.example/my.json"), "https://x.example/my.json");
}

#[test]
fn xml_queries() {
    let doc = xml::Doc::parse_utf8("<html><body><div class='a info b'><p>own <em>x</em> tail</p><a href='/h'>l</a></div></body></html>", "http://x/");
    let p = doc.query("//div[contains(@class,'info')]//p", None);
    assert_eq!(p.len(), 1);
    assert_eq!(p[0].text(), "own x tail");
    let a = doc.query("//a", None)[0];
    assert_eq!(a.attr("href"), "/h");
    assert_eq!(doc.query("//a/@href", None)[0].attr("x"), "/h", "an attribute node gives its value");
    assert_eq!(doc.query("./em", Some(p[0])).len(), 1);
}

// ---------- offline -------------------------------------------------------------------------

#[test]
fn offline_details_and_pinned_covers() {
    let t = setup("offline");
    let online = Arc::new(std::sync::atomic::AtomicBool::new(true));
    let o = online.clone();
    let router = demo_router();
    let s = serve(move |r| if o.load(Ordering::SeqCst) { router(r) } else { Resp::new(503, "down") });
    use_demo(&s);
    let url = "/manga/m1.html";

    // Online: the answer is saved.
    let d = request(json!({"cmd": "details", "source": "demo", "url": url})).unwrap();
    assert!(d.get("offline").is_none());
    let n = d["chapters"].as_array().unwrap().len();

    // Offline (also after a restart): the saved copy, marked as such.
    online.store(false, Ordering::SeqCst);
    restart(&t);
    let d = request(json!({"cmd": "details", "source": "demo", "url": url})).unwrap();
    assert_eq!(d["offline"], true);
    assert_eq!(d["details"]["title"], "葬送的芙莉莲");
    assert_eq!(d["details"]["url"], url);
    assert_eq!(d["chapters"].as_array().unwrap().len(), n);

    // Never opened and nothing downloaded: still an error.
    assert!(request(json!({"cmd": "details", "source": "demo", "url": "/manga/other.html"})).is_err());

    // A favourite's cover survives clearing the cache; other images do not.
    let cover = "https://img.example/cover.jpg";
    call(json!({"cmd": "library_add", "manga": {"source": "demo", "url": url, "title": "x", "cover": cover}})).unwrap();
    let _ = std::fs::create_dir_all(cache::dir());
    std::fs::write(cache::path_for(cover), jpeg(100)).unwrap();
    let other = cache::path_for("https://img.example/page.jpg");
    std::fs::write(&other, jpeg(100)).unwrap();
    call(json!({"cmd": "cache_clear"})).unwrap();
    assert!(std::path::Path::new(&cache::path_for(cover)).exists());
    assert!(!std::path::Path::new(&other).exists());
}
