# Comicat design

A Nintendo Switch homebrew (.nro) manga reader. The reader takes its ideas from
[Uchiyomi](https://github.com/AngeloSha/uchiyomi) (webtoon-first reader, straight scroll into
the next chapter, wide-page split, border crop, game-controller reading, offline downloads).
It ships without any manga source: sources are WebAssembly plugins the user installs (section 2).

Local reference clone (read only, do not change): `~/Projects/switch/uchiyomi`. The build and core plumbing come from
`~/Projects/switch/VidFox`. Copy files from it and do not change it.

## 1. Architecture

Same split as VidFox, which already runs on hardware:

- `rust/` crate `yomi-core`, a `staticlib`, `no_std` + `alloc` (the Switch target
  `aarch64-nintendo-switch-freestanding` has no Rust std). It holds HTTP, the source plugin host, stores,
  the image cache, downloads and worker pools, behind a small JSON C ABI (section 4).
  Threads, locks, files and the clock come from the C++ host (`src/host/host.cpp`), and HTTP
  goes through libcurl. HTML parsing uses libxml2's HTML parser plus XPath. Copy and rename
  VidFox's `host.rs`, `curl.rs`, `http.rs`, `pool.rs`, `sync.rs`, `storage.rs`, `xml.rs`,
  `util.rs`, `test_host.rs`, `build.rs` and `src/host/host.cpp` (prefix `kz_` becomes `yomi_`).
- `src/app/` is C++17 on borealis (copy VidFox's `library/borealis` submodule setup and
  `patches/borealis-desktop-keys.patch`). The UI holds no business logic: it sends JSON commands,
  polls results, and decodes and draws images.
- No mpv or ffmpeg. Extra libraries: `switch-libwebp` (portlibs) and `stb_image` (borealis
  already vendors it) for decoding.
- Build: the `nxzoo-build` Docker image (devkitA64 + nightly Rust + rust-src) for the NRO,
  and a macOS desktop build (brew `rust`, `curl`, `libxml2`, `webp`) for UI testing.

Crates allowed (they must build `no_std` + `alloc`): `serde`, `serde_json`, `wasmi` (the plugin
interpreter), `sha2` (plugin checksums). Anything else needs a reason in the PR.

## 2. Sources

**No source is built in.** A source is a plugin: a WebAssembly module built with the SDK in
`plugins/sdk` (see `plugins/README.md`). The user enters a source repository (a folder with an
`index.json`, or a GitHub repository) under 设置 → 漫画源 and installs plugins from it, or copies
`.wasm` files into `<data>/plugins/`. Keep it that way: no source code, source names, site URLs or
captured site responses in this repository (code, tests, fixtures, docs, screenshots).

`rust/src/plugin.rs` loads every `<data>/plugins/*.wasm` into the wasmi interpreter and wraps each
in the core's `Source` trait (`rust/src/source/mod.rs`), so the rest of the core (cache,
downloads, offline copies, library refresh) is unchanged:

```rust
pub trait Source: Send + Sync {
    fn id(&self) -> &'static str;           // from the plugin's info
    fn name(&self) -> &'static str;
    fn filters(&self) -> Vec<FilterDef>;     // for the browse screen
    fn popular(&self, page: u32) -> Result<MangaPage>;
    fn latest(&self, page: u32) -> Result<MangaPage>;
    fn search(&self, page: u32, query: &str, filters: &FilterState) -> Result<MangaPage>;
    fn details(&self, manga_url: &str) -> Result<(MangaDetails, Vec<Chapter>)>;
    fn pages(&self, chapter_url: &str) -> Result<Vec<PageImage>>;
    fn image_headers(&self, image_url: &str) -> Vec<(String, String)>; // UA, Referer...
    fn image_rate(&self, image_url: &str) -> Option<Rate>;
    fn force_http11(&self) -> bool;
}
```

- ABI version 1 (documented in `plugins/sdk/src/lib.rs`): plugin exports `comicat_abi`,
  `comicat_alloc`, `comicat_call`, `comicat_result`; host imports `comicat.host_call` and
  `comicat.host_take`. Calls are JSON (`{"m": method, ...}` → `{"ok": ..}` / `{"err": ".."}`);
  host operations are frames (u32 LE JSON length, JSON, raw bytes).
- Host operations: `http` (libcurl, through `net::send`: per-host rate limit, the plugin's own
  cookie jar keyed by its id, `only_cookie`), `url_resolve`, `html_parse` / `xpath` /
  `node_text` / `node_attr` / `html_free` (libxml2; documents are freed when a call ends),
  `setting_get` / `setting_set` (`plugin_settings.json`, per plugin), `cookie_get`, `log`, `time`.
- Instances: one module per plugin, a pool of instances (up to 4 idle kept, more created while
  calls overlap), 96 MB memory limit each. A trapped instance is dropped. Worker threads have
  512 KB stacks for the interpreter.
- Repository: `index.json` = `{"name", "sources": [{id, name, version, file, sha256}]}`;
  `file` is relative to the index. Install checks the SHA-256 (when given), loads the module to
  validate it and checks the id matches, then writes `<data>/plugins/<id>.wasm`.
- Each plugin declares its settings (`text` / `bool`); the UI renders them generically.

Models (serde, these are also the JSON the UI sees):

- `MangaSummary { source, url, title, cover, author?, genre? }`
- `MangaPage { items: [MangaSummary], has_next }`
- `MangaDetails { source, url, title, cover, author, genre, description, status: "ongoing"|"completed"|"unknown" }`
- `Chapter { url, name, group?, number: f32, date?: i64 }`, newest first (as each site gives it)
- `PageImage { index, url }`
- `FilterDef { key, title, options: [[value,label]], default }`, `FilterState = map key→value`

Sources must turn parse failures into errors that carry the URL and the first 300 characters
of the body (`net::parse_error` in the SDK), never an empty list.

## 3. Core services

- **HTTP** (from VidFox `http.rs`): per-request headers, a forced HTTP/1.1 option, POST
  forms, the status code and Set-Cookie exposed, a 20 s timeout, gzip. Per-host rate limiter
  (token bucket) in core.
- **Image cache**: `image(source, url)` downloads with `source.image_headers(url)` into
  `<data>/cache/img/<fnv64(url)>.<ext>` (write to `.part`, then rename) and returns the path. If
  the file is already cached it returns at once. LRU eviction by mtime once the cache passes
  300 MB, checked 8 s after startup and every 50 writes. Its own pool of 4 workers. Covers and pages
  share it.
- **Stores** (JSON files in the data dir, written atomically via `.tmp` + rename):
  - `library.json`: favourites `{source,url,title,cover,added_at,last_chapter_count}`
  - `history.json`: per manga `{source,url,title,cover,chapter_url,chapter_name,page,updated_at}`,
    newest first, capped at 500
  - `read.json`: set of read chapter URLs per manga
  - `settings.json`: `{reader_mode:"paged_rtl"|"paged_ltr"|"webtoon", reader_rotation:0|90|270, split_wide, crop_borders,
    disabled_sources:[...]}`; `plugin_settings.json`: `{plugin id: {key: value}}`; `plugin_repo.txt`
  - `cookies.json`: per-source cookie jar
- **Downloads**: a queue of chapters. Each gets its page list and then every image, written to
  `<data>/downloads/<source>/<fnv(manga_url)>/<fnv(chapter_url)>/NNNN.<ext>` plus `meta.json`
  (manga and chapter info, page count). 1 chapter at a time; images per chapter = setting
  `download_threads` (设置 → 下载线程数, 1–6, default 2; more errors out on the Switch). States
  `queued|running|paused|done|error`, persisted in `downloads.json` and resumed after restart.
  When a downloaded chapter is opened, `pages` returns `file://` paths and makes no network
  call.
- **Offline**: every `details` answer is saved to `<data>/offline/<source>/<fnv(url)>.json`
  and returned (with `offline: true`) when the source fails; a manga with downloads but no copy
  gets a page built from its download records. Favourites are saved on `library_add` and at
  start; covers of favourites and downloads are never evicted or cleared.
- **Library update check**: 8 s after startup (`offline::keep_library`, every favourite; with the startup eviction it is held back so it does not compete with window creation for the SD card: run at once they made the window take 2.2 s instead of ~0.1 s), on `library_refresh` (Y on 书架, serially, rate limited) and whenever `details` loads
  online, the chapter list is saved. `library_updates` lists favourites that have history with
  `unwatched` = chapters of the same group newer than the history chapter. Opening the manga
  does not clear it; reading the newest chapter does.

Data dir: Switch `sdmc:/switch/Comicat/`, desktop `~/.comicat/` or `$COMICAT_HOME`.

## 4. C ABI (`rust/include/yomi_core.h`), fixed contract

```c
void     yomi_init(const char *data_dir, const char *cacert_path_or_null);
uint64_t yomi_request(const char *json_cmd); // async, runs on a core pool, returns id > 0
char    *yomi_poll(uint64_t id);             // NULL while pending; else result JSON (caller frees)
void     yomi_cancel(uint64_t id);           // result is dropped; in-flight HTTP aborts if possible
char    *yomi_call(const char *json_cmd);    // sync, for cheap local commands only
void     yomi_free(char *s);
```

Every result is `{"ok":true,"data":<...>}` or `{"ok":false,"error":"<中文 readable message>"}`.

Async commands (`yomi_request`):

| cmd | args | data |
|---|---|---|
| `popular` | source, page | MangaPage |
| `latest` | source, page | MangaPage |
| `search` | source, page, query, filters{} | MangaPage |
| `search_all` | query | `[{source, name, ok, error?, items}]`, all enabled sources searched in parallel |
| `details` | source, url | `{details, chapters, read:[url], downloaded:[url], history?}` |
| `pages` | source, chapter_url | `{pages:[{index, url}], offline:bool}` |
| `image` | source, url | `{path}`; a `file://` URL returns its local path immediately |
| `library_refresh` | | `[{source,url,unwatched,error?}]` |
| `library_updates` | | `[{source,url,unwatched}]` (unwatched > 0) |
| `download_enqueue` | source, manga{url,title,cover}, chapters:[{url,name}] | `{queued:n}` |
| `download_delete_manga` | source, manga_url | `{deleted:n}`; removes every record of that manga in any state (queued ones vanish, running ones are stopped and waited for), deletes `downloads/<source>/<fnv(manga_url)>/`, persists `downloads.json`. Also valid through `yomi_call`, but it can wait up to ~10 s for a running job, so the UI uses `yomi_request` |

Sync commands (`yomi_call`):

| cmd | args | data |
|---|---|---|
| `sources` | | `[{id,name,enabled,filters:[FilterDef]}]` of installed plugins |
| `plugin_installed` / `plugin_reload` / `plugin_repo` / `plugin_repo_set` / `plugin_uninstall` / `plugin_settings` / `plugin_setting_set` | see `rust/include/yomi_core.h` | |
| `library_list` / `library_add` / `library_remove` / `library_contains` | manga / source,url | list / bool |
| `history_list` / `history_save` / `history_remove` | entry | list |
| `mark_read` | source, manga_url, chapter_urls[], read:bool | |
| `settings_get` / `settings_set` | partial settings object | settings |
| `download_list` | | `[{id,source,manga_url,manga_title,manga_cover,chapter_url,chapter_name,state,done,total,error?}]` |
| `download_pause` / `download_resume` / `download_delete` | id | |
| `cache_clear` | | `{freed_bytes}` |
| `version` | | `{core}` |

## 5. UI (borealis, 1280×720)

Tabs (left sidebar, as in VidFox):

1. **书架**: favourite covers grid with a "n 话未看" badge (see library update check); Y = check for updates
   (`library_refresh`).
2. **浏览**: source list → source screen with 热门 / 最新 / filters (one dropdown per FilterDef),
   cover grid with infinite paging (load the next page when focus reaches the last row).
3. **搜索**: swkbd input (`brls::Application::getImeManager()`), results grouped by source as each
   answers; failing sources show their error line.
4. **历史**: list, A = continue at the saved page, X = remove.
5. **下载**: rows with progress; A open, X pause/resume, Y delete.
6. **设置**: reader mode, reader rotation, split wide pages, crop borders, 漫画源 (repository address,
   install / update / remove, per-source on/off and settings, load errors), clear cache
   (shows size), version and build time.

**Manga page**: cover + title/author/genre/status/description (A on the description opens the
full
text in a dialog with a close button); buttons 继续阅读 / 从第一话开始 / 收藏 / 下载全部 / 删除下载
(confirm, then `download_delete_manga`; "没有已下载的章节" when nothing is downloaded or queued); the
chapter list (group headers when a source sets `Chapter.group`), read chapters dimmed. Each row's detail text shows the live
download state: 排队中 / 下载中 done/total / 已暂停 / 下载失败 / ↓ 已下载, plus 已读. While any chapter of
the manga is queued or running the page polls `download_list` once per second (a borealis
`RepeatingTimer`, stopped when nothing is active or the page is destroyed), also on load.
A read, Y toggle read, X opens a download dialog with three buttons: 下载本话 / 从这一话下载到最新
（共 N 话）(chapters i … 0, oldest first, skipping downloaded and already queued ones) / 取消.

**Reader** (full screen, its own view, no borealis list):

- Modes: `paged_rtl` (default for manga), `paged_ltr`, `webtoon` (continuous vertical).
- Page-turn buttons, the same in every mode: **L1 and R1 = next page, L2 and R2 = previous page**
  (`stepPage(1)` / `stepPage(-1)`; webtoon = one screen, and the next chapter follows past the end).
  With the L3 overlay open, L1/R1 jump +10 pages and L2/R2 jump −10.
- Paged: ←/→ (direction follows the mode) = previous / next page; past the last page
  the next chapter loads (with a short "下一话：…" overlay); Y cycles zoom (fit height → fit width → 2× →
  fit), right-stick click resets it, right stick pans when zoomed; double-tap zooms on the touch screen,
  and swipes turn pages.
- Webtoon: ↑/↓ and the left stick scroll smoothly (hold = faster), and the next chapter is appended
  below as the end approaches (as in Uchiyomi). Touch drag scrolls with inertia.
- Rotation (setting `reader_rotation` 0 | 90 | 270, L3 overlay row and 设置 tab): the whole reader
  draw sits in an nvg translate/rotate so layout, pan clamps and culling work in the portrait
  logical viewport (720×1280). 90 = Switch turned clockwise (right Joy-Con at the bottom), 270 =
  counter-clockwise. D-pad and both sticks are rotated into logical directions, touch points and
  deltas are inverse-rotated. Decode targets use the logical viewport (webtoon width cap = logical
  width, ×2 when rotated; paged box = logical viewport ×2); paged pages are re-decoded when the
  orientation flips, webtoon textures are reused. Desktop hook: `--rotate 0|90|270`.
- Wide-page split (paged mode, setting): a page with width > height × 1.2 is shown as two
  halves in the reading order. Crop borders (setting): trim uniform white or black margins
  (sample rows and columns, tolerance 16).
- L3 (left stick click) opens an overlay (`+` is borealis global quit): chapter name, page n/N slider, mode switch, previous / next chapter.
  B closes the reader. Progress (chapter + page) is saved on every page change (debounced
  1 s) and on exit, and a chapter counts as read once its last page is shown.
- Images: request via `image`, decode on a worker thread (stb_image for jpeg/png/gif, libwebp
  for webp; sniff magic bytes, ignore extensions), downscale so width ≤ 1280 (paged: fit
  inside 1280×720 × 2 for zoom headroom), and split into tiles of at most 2048 px height
  before upload to nanovg on the UI thread. Keep the current page ±3 decoded (webtoon: what
  is visible ±2 screens) and free textures outside that window. Show a spinner while a page
  loads and an error tile with "A 重试" when it fails.

Network access must never block the UI thread. The UI polls `yomi_poll` once per frame for
the ids it owns and cancels the ids that belong to views it closes.

## 6. Tests and acceptance

- `cd rust && cargo test`: offline, against a local HTTP server (`testkit.rs`). The tests install
  the demo plugin (`plugins/demo`, prebuilt into `rust/tests/plugins/` by `plugins/build.sh`):
  plugin install from a repository (SHA-256, bad ids, broken modules), settings, uninstall, HTTP /
  XPath / cookies through the host, overlapping calls, image cache hit/miss/eviction, downloads
  (parallel, resume, pause, delete), offline copies, library refresh, stores round trip.
- Feature `testkit` exposes the same harness to a source repository's own tests (the plugins run
  inside the real core).
- `tools/cli` (`yomi_cli`): `probe <installed source id> [query]` runs the live flow popular →
  search → details → pages → first image, and prints timings and errors.
- macOS desktop build runs: browse, search, details, reader in all three modes.
- NRO builds in Docker: `build-switch/Comicat.nro`, with an icon and the title "Comicat".

Acceptance (checked by the reviewer): `cargo test` green; the mac build opens a chapter in every reader mode; the NRO builds; no network call
on the UI thread; the README documents build, controls, data paths and limits.

## 7. Out of scope (v1)

Connecting to an Uchiyomi server, trackers, Cloudflare JS challenges, local CBZ import.
