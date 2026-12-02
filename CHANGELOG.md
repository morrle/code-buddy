# Changelog

**English** | [简体中文](./CHANGELOG_zh.md)

All notable published releases of **code-buddy** (firmware, companion Rust CLI, and built-in `.n4p` desktop plugins) are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

> **Single Source of Truth**: The project version is maintained in the root [`VERSION`](./VERSION) file and automatically injected into both the ESP-IDF firmware and the Rust CLI at build time. Use `python3 scripts/release.py` to bump versions and create annotated release tags with changelog notes.

## [0.5.3] - 2026-12-02

### Added
- Embedded **Desktop 2 — Multi-Agent Task Board** (`desktop2_agent.n4p`, ~6.6 KB) directly inside the ESP32-S3 firmware (`default_desktop2_n4p.h`): automatically installed to slot 2 on fresh boot or when upgrading from older firmware, preserved as removed if explicitly deleted by the user, and restored alongside Desktop 1 on factory reset.
- Generalized `plugins/tools/pack_plugin.py --emit-header` to derive header guards and C++ symbols automatically for any `.n4p` plugin.

### Changed
- Simplified Desktop 2 quick-start instructions in `README.md` and `README_zh.md` (no manual `code-buddy desktop add` step required).
- Preserved Markdown section headings in annotated release git tags (`--cleanup=verbatim` in `scripts/release.py`).

## [0.5.2] - 2026-12-02

### Added
- Centralized project versioning via root [`VERSION`](./VERSION) file, injected automatically into ESP-IDF firmware (`PROJECT_VER` / `note4_version.h`) and Rust CLI (`cli/build.rs` -> `CB_APP_VERSION`), removing scattered hardcoded version literals across firmware and CLI sources.
- Added bilingual release changelogs ([`CHANGELOG.md`](./CHANGELOG.md) & [`CHANGELOG_zh.md`](./CHANGELOG_zh.md)) and release helper scripts (`scripts/release.py`, `scripts/extract_changelog.py`) for one-command version bumps, consistency checks, annotated git tags with release notes, and automated GitHub Release notes extraction in CI.

### Fixed
- Aligned ZCode `hooks.events` configuration schema and Antigravity `Stop` hook payload handling in `code-buddy agent init` and `code-buddy agent serve`.

## [0.5.1] - 2026-12-02

> Note: Published under Git tag `v0.51`; subsequent releases strictly follow `vX.Y.Z` tag formatting.

### Added
- **Desktop 2 — Multi-Agent Task Board** (`plugins/desktop2_agent` -> `plugins/dist/desktop2_agent.n4p` and interactive HTML prototype `prototype/desktop2_agent.html`) with 1bpp Codex / Antigravity / ZCode icons, priority alerting (`待审批`, `待确认`, `异常中断`, `执行中`, `已完成`), multi-page pagination (4 tasks/page, up to 16 tasks), 15s local elapsed timer, `>12` completed-task auto-pruning, and UTF-8 pixel-width ellipsis truncation.
- **CLI Multi-Agent Hooks Hub**: `code-buddy agent init` (`--codex`, `--zcode`, `--agy`, `--all`, `--status`, `--remove`) and on-demand local aggregator `code-buddy agent serve` pushing live task updates over USB / Wi-Fi / BLE via `desktop.push_data`.
- Firmware plugin runtime & CLI RPC extensions for `desktop.push_data`, dynamic icon/pill bindings, and local sub-page slicing.
- Device preview screenshots (`docs/images/`) and expanded Desktop 1 & Desktop 2 documentation in `README.md` and `README_zh.md`.

### Changed
- Reworked hardware button gestures: long-press `UP`/`DOWN` (1.5s) to switch desktops/Minus-One, simultaneous `UP+DOWN` (3.0s) for safe shutdown, short-press `UP`/`DOWN` for in-desktop paging, and double-click `OK` to clear completed tasks (synced back to the Hub).
- Dropped macOS `x86_64` CI target and upgraded GitHub Actions workflow actions to Node 24-compatible versions.

### Fixed
- Hardened firmware long-run stability and multi-day battery standby power: PSRAM offload for `>=4KB` allocations and external mbedTLS memory, 64KB reserved internal SRAM, FreeRTOS tickless automatic light sleep (paused while USB connected), BLE modem sleep (`+3 dBm`), automatic Wi-Fi exponential-backoff reconnect in `always_on` mode, 800ms push coalescing, and shadow-diffed EPD skip to prevent redundant screen flashes.

## [0.5.0] - 2026-12-01

### Added
- Initial open-source release of **code-buddy** ESP32-S3 e-paper desk companion firmware for Zectrix Note 4 (`SSD2683` 4.2" 400×300 e-paper, `PCF8563` RTC, `ES8311` audio codec, battery latch & button controls).
- Decoupled single-file `.n4p` desktop plugin runtime, packager/verifier (`plugins/tools/pack_plugin.py`), transactional flash updates with automatic rollback, and default **Desktop 1 — Weather & Clock Dashboard** (`plugins/dist/desktop1_weather.n4p`).
- Permanent **Minus-One Screen** featuring real-time system gauges (CPU, RAM, Flash, Battery) and a live UTF-8 CLI text/log stream viewer.
- Complete on-device **Settings UI** (audio & Mandarin hourly voice chimes, display & CJK bitmap fonts, time/lunar calendar & weather, resilient network sync with backoff, system maintenance, about).
- Cross-platform **Rust Companion CLI** (`cli/`) supporting Bluetooth BLE, Wi-Fi (mDNS + HTTP/WebSocket), and USB-Serial/JTAG for device discovery, `.n4p` plugin management, live `logs -f`, log/HTTP/WS streaming, Wi-Fi/location setup, hardware diagnostics, and firmware backup.
- GitHub Actions CI/CD workflow (`.github/workflows/build.yml`) outputting merged ESP32-S3 firmware images, macOS/Windows CLI binaries, SHA-256 checksums, and GitHub Releases on `v*` tags.

[0.5.3]: https://github.com/morrle/code-buddy/compare/v0.5.2...v0.5.3
[0.5.2]: https://github.com/morrle/code-buddy/compare/v0.51...v0.5.2
[0.5.1]: https://github.com/morrle/code-buddy/compare/v0.5.0...v0.51
[0.5.0]: https://github.com/morrle/code-buddy/releases/tag/v0.5.0
