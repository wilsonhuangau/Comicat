# Comicat — development notes

> 面向开发者的技术文档（英文）。用户说明见 [README](../README.md)。

A Nintendo Switch homebrew (.nro) manga reader: a [borealis](https://github.com/xfangfang/borealis)
C++17 UI over a Rust core (`rust/`, JSON C ABI in `rust/include/yomi_core.h`). **No manga source
is built in**: sources are WebAssembly plugins the user installs from a repository they choose
(`rust/src/plugin.rs`, SDK and example in `plugins/`). Do not add source code, source names, site
URLs or captured site responses to this repository. See `DESIGN.md` section 2 and
`plugins/README.md`.

## Build

NRO (Docker image `nxzoo-build`, see `tools/docker/Dockerfile`):

    docker run --rm -v $PWD:/src -v nxzoo-cargo:/opt/cargo/registry -w /src nxzoo-build bash -c \
      'cmake -B build-switch -DPLATFORM_SWITCH=ON -DUSE_DEKO3D=OFF -DCMAKE_BUILD_TYPE=Release && make -C build-switch -j8 Comicat.nro'

First, once: `tools/build_curl_switch.sh` builds mbedTLS 3.6 into `library/mbedtls-switch/` and
curl on it into `library/curl-switch/` (gitignored; CMake links both in place of devkitPro's
curl and mbedTLS). devkitPro's curl does TLS through the system ssl service, which allows only
about 8 connections per app; past that, downloads fail with "SSL connect error". devkitPro's
mbedTLS is 2.28, which speaks TLS 1.2 only; some sites refuse TLS 1.2 since 2026-12.

macOS desktop (brew `cmake rust webp curl libxml2`): `tools/run_mac.sh` (real core) or
`YOMI_STUB=1 tools/run_mac.sh` (CMake option `YOMI_STUB_CORE=ON`: C++ stub core with canned data and
local test images from `tools/stub/images`, regenerate with `tools/stub/gen_images.py`).
Test hooks: `-d`, `--mode paged_rtl|paged_ltr|webtoon`, `--rotate 0|90|270`, `--reader <source> <manga url> [chapter]`, `--manga <source> <manga url>`, `--source <source id>`.
Submodule: `git submodule update --init --recursive`; run_mac.sh applies `patches/borealis-desktop-keys.patch`. `patches/borealis-focus-safety.patch` (Box::removeView forgets the removed child as the remembered focus target; without it, navigating back into a list that lost its last-focused row crashes) is also applied in the tree; re-apply it after updating borealis. `patches/borealis-pop-focus.patch` and `patches/borealis-integrity.patch` (from VidFox, apply in that order after the others) are applied too: closing a page moves focus out of it, `~View` clears every borealis pointer to the view (focus, focus stack, deletion pool, remembered focus, touch responders), and `brls::Integrity` checks that state twice a second (at once if the focus points at a deleted view; a full walk costs 3-8 ms on the Switch, too much for every frame) and logs `integrity: …` errors (repairing them) if anything still dangles. `log.txt` is line-buffered (borealis never flushes on the Switch) and `crash_last.txt` starts with an `app:` line naming the build. VidFox has the UI tests for it (`--uitest`).

## PS Vita build (experimental)

After wiliwili's PSV port: same code, `PLATFORM_PSV`, borealis' SDL2 + OpenGL ES 2 (PVR_PSP2) driver.

```sh
tools/build_psv.sh        # -> build-psv/Comicat.vpk (title id NXZO00002)
```

- Toolchain: wiliwili's prebuilt image `xfangfang/wiliwili_psv_builder:latest` (vitasdk, SDL2, PVR_PSP2, libmpv 0.36, FFmpeg, curl on mbedTLS, libwebp, libxml2). It is amd64 only; on Apple Silicon it runs under Rosetta (an occasional `internal compiler error: Segmentation fault` is Rosetta: just run it again). The Rust core is built first in the `nxzoo-build` image (`-Zbuild-std=core,alloc --target armv7-sony-vita-newlibeabihf`; the core only needs `core` + `alloc`), then linked in the vita image, which has no Rust. `pool::low_resource()` is always on for the Vita.
- Packaging is shared: `psv/nxzoo_psv.cmake` and `psv/template.xml.in` come from `nx-zoo/shared` (`tools/sync-shared.sh`); the LiveArea images in `psv/sce_sys` from `nx-zoo/tools/psv_livearea.py`. The VPK carries `app0:resources` (app resources + borealis fonts) and `app0:module` (the PVR_PSP2 GLES driver borealis loads at start).
- Data: `ux0:data/Comicat` (log.txt, log_prev.txt as on the Switch).
- Memory: extended mode (`ATTRIBUTE2=12`), `_newlib_heap_size_user` 220 MiB and `sceLibcHeapSize` 24 MiB (the GLES driver allocates from the libc heap), set in `src/app/main.cpp`.
- Platform code is `#ifdef __PSV__`; desktop-only code is `#if !defined(__SWITCH__) && !defined(__PSV__)`. vitasdk's `dirent` has no `d_type` (use `SCE_S_ISDIR(e->d_stat.st_mode)`).
- Online update: the PSV build looks for a `Comicat.vpk` release asset, downloads it to `ux0:data/Comicat/` and asks the user to install it with VitaShell (a VPK cannot replace itself).

## Controls

| Where | Button | Action |
|---|---|---|
| Lists / tabs | D-pad, A, B | move, open, back |
| 书架 | A / X / Y | open / remove / check for updates |
| 浏览 / 搜索 | A / X | open manga / favourite; endless paging in a source |
| 历史 | A / X | continue at saved page / remove |
| 下载 | A / X / Y | open / pause-resume / delete |
| Manga page | A / X / Y | read chapter / download menu (this chapter, or from this chapter to the latest) / toggle read |
| | 删除下载 button | delete every downloaded and queued chapter of this manga |
| Reader, paged | ←/→ | next/previous page (direction follows the mode) |
| Reader, any | L1 / R1 | next page (webtoon: one screen down; continues into the next chapter); with the L3 overlay open, +10 pages |
| | L2 / R2 | previous page (webtoon: one screen up); with the L3 overlay open, −10 pages |
| Reader, paged | Y | cycle zoom: fit, fit width, 2x |
| | right-stick click | reset zoom |
| | right stick, touch drag | pan when zoomed |
| | left-stick flick | turn page |
| | D-pad up/down | pan when zoomed |
| | swipe, tap edges, double tap centre | turn page, zoom |
| Reader, webtoon | ↑/↓, left stick | scroll (hold = faster) |
| | Y / right-stick click | cycle zoom (1x, 1.5x, 2x) / reset |
| | touch drag | scroll with inertia |
| Reader, any | L3 | overlay: page slider, mode, previous/next chapter, rotation (0° / 90° / 270°) |
| | rotation 90 / 270 | portrait reading; 90 = Switch turned clockwise (right Joy-Con at the bottom). D-pad, sticks and touch follow the rotated screen |
| | A | retry a failed page |
| | B | close (saves progress) |

Desktop stand-ins: Enter=A, Esc=B, X, Y, A/D = L1/R1 (next page), Z/C = L2/R2 (previous page), `-` / `=` = − / +, M = L3 (reader menu), arrows = D-pad,
Space = next page / screen, mouse drag and wheel scroll.

## Data

`sdmc:/switch/Comicat/` on the Switch (library, history, read, settings, `plugins/*.wasm`, `plugin_settings.json`,
`plugin_repo.txt`, cookies, cache, downloads,
`log.txt`); `~/.comicat/` or `$COMICAT_HOME` on desktop. An optional CA bundle at
`sdmc:/switch/Comicat/cacert.pem` is passed to the core.

## Tests

`cd rust && cargo test` (offline; installs the demo plugin from `rust/tests/plugins/`). After
changing the SDK or the demo plugin, rebuild those with `plugins/build.sh` (Docker image
`nxzoo-build` plus the wasm32 target, or a local rustup with `wasm32-unknown-unknown`).

## Limits

- No WebView: Cloudflare / JS challenges cannot be solved.
- Pages are decoded at most 2560x1440 (paged) or 1280 wide (webtoon); GIF shows its first frame.

## Credits and licenses

Plugins run in [wasmi](https://github.com/wasmi-labs/wasmi) (MIT / Apache-2.0). Reader ideas from
[Uchiyomi](https://github.com/AngeloSha/uchiyomi) (MPL-2.0). UI: borealis (Apache-2.0). Font: Noto
Sans SC (SIL OFL, `resources/font/OFL-NotoSansSC.txt`). Decoding: stb_image, libwebp.

## Power (Switch)

- `patches/borealis-idle-render.patch` (applied in the tree; re-apply after updating borealis):
  with `Application::setIdleRendering(true)` the main loop draws only when something may have
  changed (input in the last second, a running animation, `Application::requestFrame()`, a
  `brls::sync` task) and at least every 250 ms; otherwise it polls input and sleeps instead of
  redrawing the same picture at 60 fps. Views that move on their own must call
  `Application::requestFrame()` while they do (the video view does on every new mpv frame).
- `src/app/power_log.cpp` (same file in VidFox, NiuTV and Comicat): once a minute a
  `power[state]:` line in the log with battery power from the MAX17050 fuel gauge (mW,
  negative = discharging), charge level and its rate, and UI frames drawn per second.
- The reader asks for frames while something moves on its own (fling, jump, zoom easing,
  loading spinner, banner fade, uploads), and `yomi::tick()` asks for one after each result.

## NX Zoo shared module (online update, crash reports)

`src/nxzoo/` is a copy of [nx-zoo/shared/nxzoo](https://github.com/wilsonhuangau/nx-zoo/tree/main/shared/nxzoo);
edit it there and run `nx-zoo/tools/sync-shared.sh`. `main.cpp` calls `nxzoo::migrateRenamedApp` (moves the
pre-rename data folder), `nxzoo::init` (crash marker + libnx exception handler), `nxzoo::onWindowReady`
(crash report prompt, daily update check) and `nxzoo::shutdown` (stops transfers, installs a downloaded
update after `romfsExit()`); the settings page adds `nxzoo::settingsCells()`. Crash positions are written as
`app+0x…` offsets: symbolize them against the `.elf` in the release's `*-symbols.zip`.

Desktop screenshots / scripted input: `NXZOO_SCREENSHOT=<png> [NXZOO_SCREENSHOT_DELAY=<s>]` or
`NXZOO_KEYS="down,a,wait:1500,shot:/tmp/x.png,quit" [NXZOO_KEYS_DELAY=<ms>]`.

## Release

`nx-zoo/tools/release.sh <App> [--publish]` builds the NRO in Docker, packages it with the symbols,
LICENSE and THIRD_PARTY.md, and (with `--publish`) tags `v<version>` and creates the GitHub release that the
in-app updater reads. Bump the version in `CMakeLists.txt` and add a `CHANGELOG.md` section first.
