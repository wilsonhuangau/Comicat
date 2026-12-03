# 漫猫源插件

漫猫不内置任何漫画源。每个漫画源都是一个 WebAssembly 插件（`.wasm`），由用户从自己选择的源仓库安装，
或者直接放进 `sdmc:/switch/Comicat/plugins/`。本目录是写插件用的东西：

- [`sdk/`](sdk)：插件 SDK（Rust crate `comicat-plugin`）。实现 `Source` trait，再写一行 `export_source!`。
- [`demo/`](demo)：示例插件，对接一个虚构的 JSON + HTML 接口，演示 HTTP、XPath、设置、Cookie、筛选和限速。
  漫猫自己的测试也用它。
- [`build.sh`](build.sh)：编译示例插件，输出到 `rust/tests/plugins/`。

请只为你有权访问的内容编写和使用漫画源。本项目不提供、不推荐任何源或源仓库。

## 写一个插件

```toml
# Cargo.toml
[lib]
crate-type = ["cdylib"]

[dependencies]
comicat-plugin = { git = "https://github.com/wilsonhuangau/Comicat" }  # 或本地 path
serde_json = "1"
```

```rust
use comicat_plugin::*;

struct MySource;

impl Source for MySource {
    fn info(&self) -> SourceInfo { /* id、名称、版本、筛选、设置 */ }
    fn popular(&self, page: u32) -> Result<MangaPage> { /* ... */ }
    // latest / search / details / pages / image_headers
}

export_source!(MySource);
```

编译：`cargo build --release --target wasm32-unknown-unknown`，产物在
`target/wasm32-unknown-unknown/release/*.wasm`。完整的例子见 [`demo/src/lib.rs`](demo/src/lib.rs)。

插件只能通过漫猫提供的接口访问外部：

| SDK | 作用 |
|---|---|
| `http::send(Request)` | HTTP 请求（漫猫的 libcurl），每个源有自己的 Cookie；可以设置按主机限速、强制 HTTP/1.1 |
| `xml::Doc` | HTML 解析和 XPath 1.0（漫猫的 libxml2） |
| `setting(key)` / `set_setting` | 这个源的设置；在 `SourceInfo::settings` 里声明的设置会出现在漫猫的设置页 |
| `cookie(host, name)` | 读这个源的 Cookie |
| `log` / `debug` | 写进漫猫的日志 |
| `now_ms` / `unix_secs` | 时间 |
| `net::*` | 可读的错误信息；`gb` 功能提供 GB18030 / GBK 编解码 |

`id` 一旦发布就不要改：书架、历史和下载都按它保存。

## 源仓库

一个目录（任意 HTTP 地址，或者 GitHub 仓库）里放 `index.json` 和插件文件：

```json
{
  "name": "我的源仓库",
  "sources": [
    {"id": "demo", "name": "示例源", "version": "1.0.0", "nsfw": false,
     "file": "demo.wasm", "sha256": "…"}
  ]
}
```

`file` 相对于 `index.json`；有 `sha256` 时漫猫会校验。漫猫 设置 → 漫画源 → 源仓库地址 填目录地址，
或 `https://github.com/<owner>/<repo>`（读 `main` 分支根目录的 `index.json`；`/tree/<分支>/<目录>` 也可以）。

## 接口（ABI 版本 1）

见 [`sdk/src/lib.rs`](sdk/src/lib.rs) 的文档。插件导出 `comicat_abi`、`comicat_alloc`、`comicat_call`、
`comicat_result`；宿主提供 `comicat.host_call` 和 `comicat.host_take`。漫猫用 wasmi 解释器运行插件，
每个实例最多 96 MB 内存。
