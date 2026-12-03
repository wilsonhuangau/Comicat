<p align="center">
  <img src="docs/assets/banner.png" alt="Comicat" width="860">
</p>

<p align="center">
  <a href="https://github.com/wilsonhuangau/Comicat/releases/latest"><img src="https://img.shields.io/github/v/release/wilsonhuangau/Comicat?style=flat-square&color=A99BE0" alt="Latest release"></a>
  <a href="https://github.com/wilsonhuangau/Comicat/releases"><img src="https://img.shields.io/github/downloads/wilsonhuangau/Comicat/total?style=flat-square&color=555" alt="Downloads"></a>
  <img src="https://img.shields.io/badge/platform-Nintendo%20Switch-E60012?style=flat-square" alt="Nintendo Switch">
  <a href="LICENSE"><img src="https://img.shields.io/github/license/wilsonhuangau/Comicat?style=flat-square&color=555" alt="Apache-2.0"></a>
</p>

<p align="center">
  <b>Read manga on your Switch</b><br>
  <a href="https://wilsonhuangau.github.io/Comicat/en/">Website</a> ·
  <a href="https://github.com/wilsonhuangau/Comicat/releases/latest">Download</a> ·
  <a href="#help">Help</a> ·
  <a href="CHANGELOG.md">Changelog</a> ·
  <a href="https://github.com/wilsonhuangau/Comicat/issues">Issues</a> ·
  <a href="README.md">中文</a>
</p>

---

Comicat (漫猫) is a manga reader for the Nintendo Switch, as a homebrew app (.nro). The UI is built on [borealis](https://github.com/xfangfang/borealis), the core is written in Rust, and the reader's interaction design follows [Uchiyomi](https://github.com/AngeloSha/uchiyomi). It supports paged and webtoon reading, portrait reading, touch and stick controls, and offline downloads.

**Comicat ships no manga sources.** Sources are plugins (WebAssembly modules) that you install from a source repo of your choice, or write yourself with the [plugin SDK](plugins/sdk).

> [!NOTE]
> The app's interface is in Chinese.

Comicat is part of the [NX Zoo](https://wilsonhuangau.github.io/nx-zoo/en/) series, together with the video player **VidFox**, the fnOS media client **NiuTV** and the cloud save service **SaveSquirrel**.

## Features

- **Source plugins**: no sources built in. Enter a source repo URL in Settings, then install, update and remove source plugins; each source can have its own settings. Popular, latest, search, sorting and infinite scrolling.
- **Three reading modes**: right-to-left pages, left-to-right pages, or continuous webtoon scrolling; the next chapter follows automatically.
- **Portrait reading**: rotate the page 90° / 270°; buttons, sticks and touch rotate with it.
- **Zoom**: fit screen, fit width or 2x; pan with the stick or by dragging, double-tap to zoom, automatic white-border cropping and splitting of wide double-page spreads.
- **Touch**: swipe to turn pages, tap the screen edges to turn pages, inertial scrolling in webtoon mode.
- **Library**: favourite manga and check for updates in one go; history resumes from the page where you stopped.
- **Offline downloads**: download one chapter, or everything from a chapter to the latest; pause, resume, and read downloads without a network.
- **Online update**: checks GitHub for new releases, verifies SHA-256, and swaps in the new version when you quit.
- **Crash reports**: after an unexpected exit, upload a privacy-scrubbed report with one tap.
- **Power saving**: no redraw while the screen is static.

## Install

**Requires**: a Switch running [Atmosphère](https://github.com/Atmosphere-NX/Atmosphere) custom firmware, with internet access.

1. Download `Comicat.nro` from [Releases](https://github.com/wilsonhuangau/Comicat/releases/latest).
2. Copy it to the SD card: `/switch/Comicat/Comicat.nro`.
3. Open Comicat from hbmenu. Holding R while launching any game (full mode) gives it more memory and faster loading.

If you used YomiNX before, Comicat moves its library, history and downloads from `/switch/YomiNX/` to `/switch/Comicat/` on first launch and deletes the old `YomiNX.nro`.

### PS Vita (experimental)

Comicat also builds for the PS Vita (after wiliwili's PSV port). It has **not been tested on real hardware yet**. You need a hacked Vita (HENkaku / Ensō) with VitaShell.

1. Build `build-psv/Comicat.vpk` with `tools/build_psv.sh` (not in Releases yet).
2. Copy the VPK to the Vita and install it from VitaShell.
3. Data is kept in `ux0:data/Comicat`.

<a id="help"></a>
## Help

### Controls

| Where | Button | Action |
|---|---|---|
| Lists / tabs | D-pad, A, B | Move, open, back |
| Library | A / X / Y | Open / remove from library / check for updates |
| Browse / search | A / X | Open manga / favourite |
| History | A / X | Resume from last page / delete |
| Downloads | A / X / Y | Open / pause or resume / delete |
| Manga page | A / X / Y | Read chapter / download menu / mark as read |
| Reader (paged) | ← / → | Next / previous page (direction follows the reading mode) |
| | Y | Zoom: fit, fit width, 2x |
| | Right stick / drag | Pan when zoomed; click the right stick to reset |
| | Left stick flick | Turn page |
| Reader (webtoon) | ↑ / ↓, left stick | Scroll (hold to speed up) |
| | Y | Zoom 1x / 1.5x / 2x |
| Reader (all) | L / R | Next page (webtoon: next screen); 10 pages at a time with the menu open |
| | ZL / ZR | Previous page (webtoon: previous screen); 10 pages at a time with the menu open |
| | Click left stick | Menu: page slider, reading mode, previous / next chapter, rotation |
| | A | Reload images that failed |
| | B | Exit reader (progress is saved) |

### FAQ

<details>
<summary><b>No sources the first time I open it?</b></summary>

Comicat ships no manga sources. Enter a source repo (a folder containing `index.json`, or a GitHub repo URL) under **Settings → Sources → Source repo URL**, then install sources from **Install / update sources**. You can also put `.wasm` source files straight into `sdmc:/switch/Comicat/plugins/`. Only use content sources you have the right to access.

The source repo format and how to write a plugin are described in [plugins/README.md](plugins/README.md).
</details>

<details>
<summary><b>A source won't open?</b></summary>

The site may be under maintenance, have moved to a new domain, or have turned on Cloudflare verification. The Switch has no browser engine and cannot pass Cloudflare or JavaScript checks, so Comicat shows the error the site returned. You can change the address in the source's settings or update the source plugin.
</details>

<details>
<summary><b>How do I read with the Switch held upright?</b></summary>

In the reader, click the left stick to open the menu and set rotation to 90° (Switch turned clockwise, right Joy-Con at the bottom) or 270°.
</details>

<details>
<summary><b>Where is my data stored?</b></summary>

`sdmc:/switch/Comicat/`: library, history, reading progress, settings, source plugins (`plugins/`), cookies, cache, downloads and logs. A custom CA certificate can go in `sdmc:/switch/Comicat/cacert.pem`.
</details>

<details>
<summary><b>How do I update? What does a crash report contain?</b></summary>

Comicat checks for a new version at most once a day; you can also check by hand under **Settings → Updates & feedback**. Once the download is verified, the new version replaces the old one when you quit Comicat. Crash reports are only sent after you tap "Upload": the version, system version, crash location and the last 150 log lines (with passwords, tokens, cookies and the last two parts of IP addresses removed). They are published in this repo's Issues.
</details>

## Building from source

See [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) and [DESIGN.md](DESIGN.md) (in Chinese). On macOS you can debug the UI with an offline stub core: `YOMI_STUB=1 tools/run_mac.sh`.

## Credits

- [Uchiyomi](https://github.com/AngeloSha/uchiyomi) (MPL-2.0): reference for the reader's interaction design.
- [wasmi](https://github.com/wasmi-labs/wasmi): the WebAssembly interpreter that runs source plugins.
- [borealis](https://github.com/xfangfang/borealis), [curl](https://curl.se), [Mbed TLS](https://github.com/Mbed-TLS/mbedtls), [libwebp](https://chromium.googlesource.com/webm/libwebp), [stb](https://github.com/nothings/stb), [Noto Sans SC](https://fonts.google.com/noto/specimen/Noto+Sans+SC).

The full list of third-party libraries and licenses is in [THIRD_PARTY.md](THIRD_PARTY.md).

## Disclaimer

Comicat is only a reader. It does not include, provide or store any manga or manga source, and does not recommend any content source. All content comes from source plugins installed by the user, has nothing to do with this project, and belongs to its authors and publishers. Please follow your local laws and support official releases. This project is for learning and exchange only and is not affiliated with Nintendo or any manga site.

## The NX Zoo series

| | App | Description |
|:---:|---|---|
| <img src="https://raw.githubusercontent.com/wilsonhuangau/VidFox/main/docs/assets/logo.png" width="48"> | [**VidFox**](https://github.com/wilsonhuangau/VidFox/blob/main/README.en.md) (影狐) | Anime, movie and TV player |
| <img src="https://raw.githubusercontent.com/wilsonhuangau/Comicat/main/docs/assets/logo.png" width="48"> | **Comicat** (漫猫) | Manga reader |
| <img src="https://raw.githubusercontent.com/wilsonhuangau/NiuTV/main/docs/assets/logo.png" width="48"> | [**NiuTV**](https://github.com/wilsonhuangau/NiuTV/blob/main/README.en.md) (牛影) | Client for fnOS media (飞牛影视) |
| <img src="https://raw.githubusercontent.com/wilsonhuangau/SaveSquirrel/main/docs/assets/logo.png" width="48"> | [**SaveSquirrel**](https://github.com/wilsonhuangau/SaveSquirrel/blob/main/README.en.md) (囤囤鼠) | Self-hosted cloud saves and play-time stats |

## License

[Apache-2.0](LICENSE).
