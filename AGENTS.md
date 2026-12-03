# AGENTS.md: Comicat

Guidance for coding agents (Codex, Claude Code and others). Read first:
`DESIGN.md` and `docs/DEVELOPMENT.md`, then the series notes in
`../nx-zoo/AGENTS.md` (Switch pitfalls shared by all apps: focus safety, idle
rendering, quitting, TLS, crash debugging).

- Sources are WebAssembly plugins (SDK in `plugins/sdk`, host in
  `rust/src/plugin.rs`). This repo ships none: never add a source, site name, URL,
  fixture or screenshot of third-party content here.
- Offline first: favourites and downloads must work with no network.
- Vendored borealis patches live in `patches/`; re-apply after updating borealis.
- Keep `CHANGELOG.md` (Unreleased section) and `docs/DEVELOPMENT.md` up to date
  with every user-visible change or hard-won lesson.
- Releases go through `../nx-zoo/tools/release.sh Comicat`.
