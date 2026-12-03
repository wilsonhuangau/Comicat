//! Example source for Comicat: a made-up site with a small JSON API and HTML detail pages. It
//! shows every part of the SDK (HTTP, XPath, settings, cookies, filters, rate limits) and is the
//! plugin the core's tests run. Point the "站点地址" setting at a server that speaks this API:
//!
//! - `GET /api/session` sets the cookie `sid` (search needs it)
//! - `GET /api/list?sort=popular|latest&page=N` and `GET /api/search?q=..&page=N` →
//!   `{"items": [{"id", "title", "cover", "author"}], "has_next": bool}`
//! - `GET /manga/<id>.html` → a page with `h1.title`, `img.cover`, `p.author`, `p.genre`,
//!   `div.intro`, `span.status` (连载中 / 已完结) and `ul#chapters li a[data-n][data-date]`
//! - `GET /api/chapter/<id>` → `{"pages": [url, ...]}`

use comicat_plugin::http::{self, Request};
use comicat_plugin::net;
use comicat_plugin::xml::{has_class, Doc};
use comicat_plugin::*;
use serde_json::Value;

struct Demo;

const UA: &str = "Comicat-Demo/1.0";
const ID: &str = if cfg!(feature = "variant") { "demo18" } else { "demo" };
const RATE: Rate = Rate { permits: 20, period_ms: 1000 };

fn base() -> String {
    let b = setting("base");
    b.trim().trim_end_matches('/').to_string()
}

fn get(url: &str) -> Result<http::Response> {
    let mut req = Request::get(url).header("User-Agent", UA);
    req.rate = Some(RATE);
    net::ok_or_err(http::send(req), url)
}

fn get_json(url: &str) -> Result<Value> {
    let res = get(url)?;
    let body = res.text();
    serde_json::from_str(&body).map_err(|_| net::parse_error("接口返回的不是 JSON", url, &body))
}

fn list(url: &str) -> Result<MangaPage> {
    let v = get_json(url)?;
    let items = v.get("items").and_then(Value::as_array).ok_or_else(|| net::parse_error("列表缺少 items", url, &v.to_string()))?;
    let s = |o: &Value, k: &str| o.get(k).and_then(Value::as_str).unwrap_or("").to_string();
    Ok(MangaPage {
        items: items
            .iter()
            .map(|o| MangaSummary {
                source: ID.into(),
                url: format!("/manga/{}.html", s(o, "id")),
                title: s(o, "title"),
                cover: abs_url(&format!("{}/", base()), &s(o, "cover")),
                author: Some(s(o, "author")),
                genre: None,
            })
            .collect(),
        has_next: v.get("has_next").and_then(Value::as_bool).unwrap_or(false),
    })
}

fn ensure_session() {
    let b = base();
    if cookie(&util::url_host(&b), "sid").is_none() {
        let _ = get(&format!("{b}/api/session"));
    }
}

impl Source for Demo {
    fn info(&self) -> SourceInfo {
        SourceInfo {
            id: ID.into(),
            name: if cfg!(feature = "variant") { "示例源 18+".into() } else { "示例源".into() },
            version: env!("CARGO_PKG_VERSION").into(),
            nsfw: cfg!(feature = "variant"),
            filters: vec![filter_def("sort", "排序", &[("popular", "热门"), ("latest", "最新")], "popular")],
            settings: vec![
                SettingDef::text("base", "站点地址", "http://127.0.0.1:8080", "输入示例站点地址（如 http://192.168.0.2:8080）"),
                SettingDef::text("hide_keywords", "屏蔽章节关键词", "", "输入要隐藏的章节关键词，用逗号分隔"),
            ],
            force_http11: false,
        }
    }

    fn popular(&self, page: u32) -> Result<MangaPage> {
        list(&format!("{}/api/list?sort=popular&page={page}", base()))
    }

    fn latest(&self, page: u32) -> Result<MangaPage> {
        list(&format!("{}/api/list?sort=latest&page={page}", base()))
    }

    fn search(&self, page: u32, query: &str, filters: &FilterState) -> Result<MangaPage> {
        if query.trim().is_empty() {
            let sort = filter_value(&self.info().filters, filters, "sort");
            return list(&format!("{}/api/list?sort={sort}&page={page}", base()));
        }
        ensure_session();
        list(&format!("{}/api/search?q={}&page={page}", base(), util::url_encode_component(query.trim())))
    }

    fn details(&self, manga_url: &str) -> Result<(MangaDetails, Vec<Chapter>)> {
        let b = base();
        let url = abs_url(&format!("{b}/"), manga_url);
        let res = get(&url)?;
        let html = res.text();
        let doc = Doc::parse_utf8(&html, &res.effective_url);
        let one = |xp: &str| doc.first(xp, None);
        let title = one(&format!("//h1[{}]", has_class("title"))).map(|n| n.norm_text()).ok_or_else(|| net::parse_error("详情 h1.title", &url, &html))?;
        let status = match one(&format!("//span[{}]", has_class("status"))).map(|n| n.norm_text()).as_deref() {
            Some("连载中") => "ongoing",
            Some("已完结") => "completed",
            _ => "unknown",
        };
        let details = MangaDetails {
            source: ID.into(),
            url: rel_url(&res.effective_url, &b),
            title,
            cover: abs_url(&res.effective_url, &one(&format!("//img[{}]", has_class("cover"))).map(|n| n.attr("src")).unwrap_or_default()),
            author: one(&format!("//p[{}]", has_class("author"))).map(|n| n.norm_text()).unwrap_or_default(),
            genre: one(&format!("//p[{}]", has_class("genre"))).map(|n| n.norm_text()).unwrap_or_default(),
            description: one(&format!("//div[{}]", has_class("intro"))).map(|n| n.norm_text()).unwrap_or_default(),
            status: status.into(),
        };
        let hidden: Vec<String> =
            setting("hide_keywords").split([',', '，']).map(|k| util::trim(k).to_lowercase()).filter(|k| !k.is_empty()).collect();
        let chapters = doc
            .query("//ul[@id='chapters']//li/a", None)
            .into_iter()
            .map(|a| Chapter {
                url: rel_url(&abs_url(&res.effective_url, &a.attr("href")), &b),
                name: a.norm_text(),
                group: None,
                number: a.attr("data-n").parse().unwrap_or(0.0),
                date: util::parse_ymd(&a.attr("data-date")),
            })
            .filter(|c| !hidden.iter().any(|k| c.name.to_lowercase().contains(k.as_str())))
            .collect();
        Ok((details, chapters))
    }

    fn pages(&self, chapter_url: &str) -> Result<Vec<PageImage>> {
        let id = chapter_url.trim_end_matches('/').rsplit('/').next().unwrap_or("");
        let url = format!("{}/api/chapter/{id}", base());
        let v = get_json(&url)?;
        let pages = v.get("pages").and_then(Value::as_array).ok_or_else(|| net::parse_error("章节缺少 pages", &url, &v.to_string()))?;
        if pages.is_empty() {
            return Err(net::parse_error("章节没有图片", &url, &v.to_string()));
        }
        Ok(pages.iter().enumerate().map(|(i, p)| PageImage { index: i as u32, url: abs_url(&url, p.as_str().unwrap_or("")) }).collect())
    }

    fn image_headers(&self, _image_url: &str) -> Vec<(String, String)> {
        vec![("User-Agent".into(), UA.into()), ("Referer".into(), format!("{}/", base()))]
    }

    fn image_rate(&self, image_url: &str) -> Option<Rate> {
        (util::url_host(image_url) == util::url_host(&base())).then_some(RATE)
    }
}

export_source!(Demo);
