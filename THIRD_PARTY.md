# 第三方组件与许可证

漫猫（Comicat）以 [Apache-2.0](LICENSE) 发布。它包含、链接或参考了下列开源项目，感谢这些项目的作者。

### 移植与参考

| 项目 | 许可证 | 关系 |
|---|---|---|
| [Uchiyomi](https://github.com/AngeloSha/uchiyomi) | MPL-2.0 | 阅读器交互设计参考（未复制代码） |

### 网络与图片

| 组件 | 许可证 | 用途 |
|---|---|---|
| [curl](https://curl.se) 8.11（`tools/build_curl_switch.sh`） | curl 许可证（MIT 类） | HTTP |
| [Mbed TLS](https://github.com/Mbed-TLS/mbedtls) 3.6 | Apache-2.0 | TLS 1.2 / 1.3 |
| [libxml2](https://gitlab.gnome.org/GNOME/libxml2) | MIT | HTML 解析 |
| [libwebp](https://chromium.googlesource.com/webm/libwebp) | BSD-3-Clause | WebP 解码 |
| [stb_image](https://github.com/nothings/stb) | MIT / 公有领域 | JPEG / PNG / GIF 解码 |
| [zlib](https://zlib.net) | zlib | 压缩 |

### Rust 核心（`rust/`）

| crate | 许可证 |
|---|---|
| [serde](https://serde.rs)、[serde_json](https://github.com/serde-rs/json) | MIT 或 Apache-2.0 |
| [wasmi](https://github.com/wasmi-labs/wasmi) | MIT 或 Apache-2.0 |
| [sha2](https://github.com/RustCrypto/hashes)（RustCrypto） | MIT 或 Apache-2.0 |
| [encoding_rs](https://github.com/hsivonen/encoding_rs)（仅插件 SDK 的可选功能 `gb`） | (Apache-2.0 或 MIT) 且 BSD-3-Clause |
| Rust `core` / `alloc`（`-Zbuild-std`） | MIT 或 Apache-2.0 |

### 在线数据

漫画来自上述漫画源对应的第三方网站。漫猫不提供、不存储任何漫画内容。

### 界面（borealis 及其内置库）

| 组件 | 许可证 | 用途 |
|---|---|---|
| [borealis](https://github.com/xfangfang/borealis)（xfangfang 分支，含本仓库 `patches/` 中的修改） | Apache-2.0 | 界面框架，git 子模块 |
| [NanoVG](https://github.com/memononen/nanovg)（deko3d / Switch 移植） | zlib | 矢量绘图 |
| [Yoga](https://github.com/facebook/yoga) | MIT | Flexbox 布局 |
| [{fmt}](https://github.com/fmtlib/fmt) | MIT | 字符串格式化 |
| [TinyXML-2](https://github.com/leethomason/tinyxml2) | zlib | XML 布局文件 |
| [nlohmann/json](https://github.com/nlohmann/json) 3.12 | MIT | JSON |
| [tweeny](https://github.com/mobius3/tweeny) | MIT | 动画缓动 |
| [libromfs](https://github.com/WerWolv/libromfs) | MIT | 桌面版资源打包 |
| [glad](https://github.com/Dav1dde/glad) | MIT / 公有领域 | OpenGL 加载 |
| [switch-libpulsar](https://github.com/p-sam/switch-libpulsar) | MIT | 系统音效 |
| [libretro-common](https://github.com/libretro/libretro-common) | MIT | 工具函数 |
| [GLFW](https://www.glfw.org) / [SDL](https://www.libsdl.org)（仅桌面版） | zlib | 窗口与输入 |

### Switch 平台

| 组件 | 许可证 | 用途 |
|---|---|---|
| [libnx](https://github.com/switchbrew/libnx) | ISC | Switch 系统接口 |
| [devkitPro / devkitA64](https://devkitpro.org) 工具链与 portlibs | 各自许可证 | 构建 |

### 其他

| 组件 | 许可证 | 用途 |
|---|---|---|
| [Noto Sans SC](https://fonts.google.com/noto/specimen/Noto+Sans+SC) | SIL OFL 1.1 | 内置中文字体，见 `resources/font/OFL-NotoSansSC.txt` |
| [Material Icons](https://github.com/google/material-design-icons) | Apache-2.0 | 图标字体，见 `resources/material/LICENSE.txt` |
| [Mozilla CA 证书列表](https://curl.se/docs/caextract.html) | MPL-2.0 | `resources/nxzoo/cacert.pem`，在线更新与崩溃报告校验 HTTPS |
| NX Zoo 共享模块（`src/nxzoo/`，来自 [nx-zoo](https://github.com/wilsonhuangau/nx-zoo)） | MIT | 在线更新、崩溃报告 |

各组件的完整许可证文本见其项目主页或本仓库中随附的文件。如有遗漏，欢迎提 Issue。
