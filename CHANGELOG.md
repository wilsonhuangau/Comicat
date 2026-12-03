# 更新日志

本项目的所有重要变更都记录在这里。格式参考 [Keep a Changelog](https://keepachangelog.com/zh-CN/1.1.0/)，版本号遵循 [语义化版本](https://semver.org/lang/zh-CN/)。

## [未发布]

### 新增
- **PS Vita 版（实验性）**：参照 wiliwili 的 PSV 移植，同一套代码编译出 `Comicat.vpk`，用 VitaShell 安装；数据放在 `ux0:data/Comicat`。在线更新会下载新的 VPK，再用 VitaShell 安装。

### 修复
- **打开速度慢**：启动时清理图片缓存（逐个检查上千个缓存文件）和刷新书架（每本收藏都走一遍漫画源）跟创建窗口抢 SD 卡，窗口要 2 秒多才出来；现在这两件事推迟到启动 8 秒后再做。
- 界面卡顿：borealis 的指针安全检查原先每一帧都遍历全部界面元素（每帧 3–6 毫秒），现在每秒两次。
- 崩溃报告更完整：日志改为逐行写入（原先崩溃时最后几 KB 会丢失），`crash_last.txt` 记录崩溃的版本和编译时间。

## [0.3.0] - 2026-12-03

### 变更
- **不再内置任何漫画源。** 漫画源改为 WebAssembly 插件：在 设置 → 漫画源 填入源仓库地址后安装、更新、卸载，
  或把 `.wasm` 文件放到 `sdmc:/switch/Comicat/plugins/`。每个源的设置（如站点地址）在源自己的设置页里。
- 源的启用状态改为 `disabled_sources`（新安装的源默认启用）。
- 书架、历史、阅读记录和已下载的章节不受影响；装回 id 相同的源后照常使用。

### 新增
- 插件 SDK（`plugins/sdk`）和示例插件（`plugins/demo`），见 `plugins/README.md`。

## [0.2.0] - 2026-12-03

第一个公开版本。

### 新增
- 改名为 **漫猫 Comicat**（原 YomiNX），加入 NX Zoo 系列，启用新图标；HOME 菜单显示中文名。
- 在线更新：每天自动检查 GitHub 最新版本，也可以在 设置 → 更新与反馈 手动检查；下载后校验 SHA-256，退出时替换。
- 崩溃报告：意外退出后可以选择上传报告（已去掉隐私信息），自动在 GitHub Issues 建档。
- 保留上一次运行的日志（`log_prev.txt`），方便排查崩溃。

### 变更
- 第一次启动会把 `sdmc:/switch/YomiNX/` 的数据移到 `sdmc:/switch/Comicat/`，并删除旧的 `YomiNX.nro`。
- 桌面版数据目录改为 `~/.comicat`，环境变量改为 `COMICAT_HOME`。

## [0.1.0] - 2026-11（未公开发布）

### 新增
- 书架（检查更新）、浏览（热门 / 最新 / 搜索 / 排序，无限加载）、历史、下载。
- 阅读器：从右往左、从左往右、条漫三种模式；自动接下一话；缩放、平移、裁白边、拆分跨页。
- 竖屏阅读（旋转 90° / 270°），触屏滑动和点击翻页。
- 离线下载单话或从某一话下到最新。
- 自带 Mbed TLS 3.6（TLS 1.3）和 curl。
- 画面不动时不重绘，省电。

[0.2.0]: https://github.com/wilsonhuangau/Comicat/releases/tag/v0.2.0
