<p align="center">
  <img src="docs/assets/banner.png" alt="漫猫 Comicat" width="860">
</p>

<p align="center">
  <a href="https://github.com/wilsonhuangau/Comicat/releases/latest"><img src="https://img.shields.io/github/v/release/wilsonhuangau/Comicat?style=flat-square&color=A99BE0&label=%E6%9C%80%E6%96%B0%E7%89%88%E6%9C%AC" alt="最新版本"></a>
  <a href="https://github.com/wilsonhuangau/Comicat/releases"><img src="https://img.shields.io/github/downloads/wilsonhuangau/Comicat/total?style=flat-square&color=555&label=%E4%B8%8B%E8%BD%BD" alt="下载量"></a>
  <img src="https://img.shields.io/badge/%E5%B9%B3%E5%8F%B0-Nintendo%20Switch-E60012?style=flat-square" alt="Nintendo Switch">
  <a href="LICENSE"><img src="https://img.shields.io/github/license/wilsonhuangau/Comicat?style=flat-square&color=555&label=%E8%AE%B8%E5%8F%AF%E8%AF%81" alt="Apache-2.0"></a>
</p>

<p align="center">
  <b>在 Switch 上看漫画</b><br>
  <a href="https://wilsonhuangau.github.io/Comicat/">官网</a> ·
  <a href="https://github.com/wilsonhuangau/Comicat/releases/latest">下载</a> ·
  <a href="#使用帮助">使用帮助</a> ·
  <a href="CHANGELOG.md">更新日志</a> ·
  <a href="https://github.com/wilsonhuangau/Comicat/issues">问题反馈</a> ·
  <a href="README.en.md">English</a>
</p>

---

漫猫是一款 Nintendo Switch 自制软件（.nro）漫画阅读器。界面基于 [borealis](https://github.com/xfangfang/borealis)，核心用 Rust 编写，阅读器的交互参考了 [Uchiyomi](https://github.com/AngeloSha/uchiyomi)。支持翻页和条漫两种阅读方式，可以竖屏阅读，支持触屏和摇杆，能离线下载。

**漫猫不内置任何漫画源。** 漫画源是插件（WebAssembly 模块），由你从自己选择的源仓库安装，或者用 [插件 SDK](plugins/sdk) 自己编写。

漫猫属于 [NX Zoo](https://wilsonhuangau.github.io/nx-zoo/) 系列，同系列还有影视播放器 **影狐**、飞牛影视客户端 **牛影** 和云存档 **囤囤鼠**。

## 功能特性

- **漫画源插件**：不内置任何源。在设置里填入源仓库地址后安装、更新、卸载源插件，每个源可以有自己的设置；热门、最新、搜索、排序，无限下拉加载。
- **三种阅读模式**：从右往左翻页、从左往右翻页、条漫（webtoon）连续滚动；看完一话自动接下一话。
- **竖屏阅读**：画面可以旋转 90° / 270°，按键、摇杆和触屏都会跟着旋转。
- **缩放**：适应屏幕、适应宽度、2 倍；摇杆或拖动平移，双击缩放，会自动裁掉页面白边、拆分横向跨页。
- **触屏**：滑动翻页、点击屏幕边缘翻页、条漫惯性滚动。
- **书架**：收藏漫画，一键检查更新；历史记录会接着上次的页码继续看。
- **离线下载**：下载单话，或从某一话一直下到最新；可暂停、继续，断网也能看已下载的漫画。
- **在线更新**：自动检查 GitHub 最新版本，下载后校验 SHA-256，退出时自动替换。
- **崩溃报告**：意外退出后可一键上传报告（去掉了隐私信息）。
- **省电**：画面不动时不重绘。

## 安装

**需要**：已运行 [Atmosphère](https://github.com/Atmosphere-NX/Atmosphere) 自制系统的 Switch，并能联网。

1. 在 [Releases](https://github.com/wilsonhuangau/Comicat/releases/latest) 下载 `Comicat.nro`。
2. 复制到 SD 卡：`/switch/Comicat/Comicat.nro`。
3. 在 hbmenu 里打开漫猫。建议按住 R 键启动任意游戏进入完整模式，内存更多、加载更快。

以前用过 YomiNX 的话，第一次启动时漫猫会把 `/switch/YomiNX/` 里的书架、历史和下载移到 `/switch/Comicat/`，并删掉旧的 `YomiNX.nro`。

### PS Vita 版（实验性）

漫猫也能编译成 PS Vita 版（参照 wiliwili 的 PSV 移植），**还没在真机上测试过**。需要已破解（HENkaku / Ensō）并装了 VitaShell 的 Vita。

1. 用 `tools/build_psv.sh` 编译出 `build-psv/Comicat.vpk`（暂时没有放进 Releases）。
2. 把 VPK 复制到 Vita，在 VitaShell 里打开安装。
3. 数据保存在 `ux0:data/Comicat`。

## 使用帮助

### 按键

| 位置 | 按键 | 作用 |
|---|---|---|
| 列表 / 标签 | 方向键、A、B | 移动、打开、返回 |
| 书架 | A / X / Y | 打开 / 移出书架 / 检查更新 |
| 浏览 / 搜索 | A / X | 打开漫画 / 收藏 |
| 历史 | A / X | 从上次的页码继续 / 删除 |
| 下载 | A / X / Y | 打开 / 暂停或继续 / 删除 |
| 漫画页 | A / X / Y | 阅读这一话 / 下载菜单 / 标记已读 |
| 阅读器（翻页） | ← / → | 下一页 / 上一页（方向跟随阅读模式） |
| | Y | 切换缩放：适应、适应宽度、2 倍 |
| | 右摇杆 / 拖动 | 放大后平移；按下右摇杆还原 |
| | 左摇杆轻推 | 翻页 |
| 阅读器（条漫） | ↑ / ↓、左摇杆 | 滚动（按住加速） |
| | Y | 缩放 1x / 1.5x / 2x |
| 阅读器（通用） | L / R | 下一页（条漫：下一屏），菜单打开时一次 10 页 |
| | ZL / ZR | 上一页（条漫：上一屏），菜单打开时一次 10 页 |
| | 按下左摇杆 | 菜单：页码滑块、阅读模式、上一话 / 下一话、旋转 |
| | A | 重新加载失败的图片 |
| | B | 退出阅读（自动保存进度） |

### 常见问题

<details>
<summary><b>第一次打开没有漫画源？</b></summary>

漫猫不内置任何漫画源。在 **设置 → 漫画源 → 源仓库地址** 填入源仓库（含 `index.json` 的目录，或 GitHub 仓库地址），再在 **安装 / 更新漫画源** 里安装；也可以把 `.wasm` 源文件直接放到 `sdmc:/switch/Comicat/plugins/`。请只使用你有权访问的内容来源。

源仓库的格式和插件的写法见 [plugins/README.md](plugins/README.md)。
</details>

<details>
<summary><b>某个漫画源打不开？</b></summary>

站点可能临时维护、换域名或开启了 Cloudflare 验证。Switch 上没有浏览器内核，无法通过 Cloudflare 或 JavaScript 验证，漫猫会显示网站返回的错误。可以在源的设置里改地址，或更新这个源插件。
</details>

<details>
<summary><b>怎么竖着拿 Switch 看漫画？</b></summary>

在阅读器里按下左摇杆打开菜单，把旋转改成 90°（Switch 顺时针转，右手柄在下）或 270°。
</details>

<details>
<summary><b>数据存在哪里？</b></summary>

`sdmc:/switch/Comicat/`：书架、历史、阅读记录、设置、源插件（`plugins/`）、Cookie、缓存、下载和日志。如果需要自定义 CA 证书，可以放在 `sdmc:/switch/Comicat/cacert.pem`。
</details>

<details>
<summary><b>怎么更新？崩溃报告会上传什么？</b></summary>

漫猫每天最多检查一次新版本，也可以在 **设置 → 更新与反馈** 手动检查；下载并校验通过后，退出漫猫即换成新版本。崩溃报告只在你点「上传」后发送：版本号、系统版本、崩溃位置和最近 150 行日志（去掉了密码、令牌、Cookie 和 IP 后两段），会公开发布在本仓库的 Issues 里。
</details>

## 从源码构建

见 [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) 和 [DESIGN.md](DESIGN.md)。macOS 上可以用不联网的 stub 核心调试界面：`YOMI_STUB=1 tools/run_mac.sh`。

## 致谢

- [Uchiyomi](https://github.com/AngeloSha/uchiyomi)（MPL-2.0）：阅读器交互参考。
- [wasmi](https://github.com/wasmi-labs/wasmi)：运行源插件的 WebAssembly 解释器。
- [borealis](https://github.com/xfangfang/borealis)、[curl](https://curl.se)、[Mbed TLS](https://github.com/Mbed-TLS/mbedtls)、[libwebp](https://chromium.googlesource.com/webm/libwebp)、[stb](https://github.com/nothings/stb)、[Noto Sans SC](https://fonts.google.com/noto/specimen/Noto+Sans+SC)。

完整的第三方库和许可证见 [THIRD_PARTY.md](THIRD_PARTY.md)。

## 免责声明

漫猫只是一个阅读器，不内置、不提供、不存储任何漫画或漫画源，也不推荐任何内容来源。所有内容来自用户自行安装的源插件，与本项目无关，版权归原作者和出版方所有。请遵守当地法律，支持正版。本项目仅供学习交流，与任天堂及各漫画网站没有任何关系。

## NX Zoo 系列

| | 软件 | 简介 |
|:---:|---|---|
| <img src="https://raw.githubusercontent.com/wilsonhuangau/VidFox/main/docs/assets/logo.png" width="48"> | [**影狐 VidFox**](https://github.com/wilsonhuangau/VidFox) | 动漫、电影、电视剧播放器 |
| <img src="https://raw.githubusercontent.com/wilsonhuangau/Comicat/main/docs/assets/logo.png" width="48"> | **漫猫 Comicat** | 漫画阅读器 |
| <img src="https://raw.githubusercontent.com/wilsonhuangau/NiuTV/main/docs/assets/logo.png" width="48"> | [**牛影 NiuTV**](https://github.com/wilsonhuangau/NiuTV) | 飞牛影视 fnOS 客户端 |
| <img src="https://raw.githubusercontent.com/wilsonhuangau/SaveSquirrel/main/docs/assets/logo.png" width="48"> | [**囤囤鼠 SaveSquirrel**](https://github.com/wilsonhuangau/SaveSquirrel) | 自托管云存档与游戏时长统计 |

## 许可证

[Apache-2.0](LICENSE)。
