# Changelog

**English** | [简体中文](./CHANGELOG_zh.md)

All notable published releases of **code-buddy** (firmware, companion Rust CLI, and built-in `.n4p` desktop plugins) are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

> **Single Source of Truth**: The project version is maintained in the root [`VERSION`](./VERSION) file and automatically injected into both the ESP-IDF firmware and the Rust CLI at build time. Use `python3 scripts/release.py` to bump versions and create annotated release tags with changelog notes.

## [0.5.7] - 2026-12-06

### Fixed
- Keep desktop navigation and Settings responsive during scheduled Wi-Fi sync by running the sync in a separate task.
- Use partial e-paper refreshes for desktop switches and Settings navigation. Skip unchanged frames, limit updates to the changed region, and periodically use a full refresh to clear ghosting.
- Remove forced full refreshes after scheduled sync to reduce display activity on standby.

## [0.5.6] - 2026-12-03

### Added
- **Desktop 2 Support for DeepSeek Desktop (`dsh`) & Claude Desktop / Code**: Extended `code-buddy agent init` (`--dsh` / `--deepseek` / `--claude` / `--claude-desktop`, included in `--all` / `--status` / `--remove`) and the local Hub (`/hook/dsh`, `/hook/claude`) to aggregate tasks from all 5 agents (**Codex**, **Antigravity**, **ZCode**, **Claude Desktop / Code**, and **DeepSeek Desktop `dsh`**):
  - **Claude Desktop / Code**: Non-destructively merges hooks into `~/.claude/settings.json` (with `.code-buddy.bak` backup), covering tool use, `AskUserQuestion`, `PermissionRequest`, `Notification` (`permission_prompt` / `elicitation_dialog`), `Stop`, and `StopFailure`, while filtering subagent events carrying `agent_id` without polluting the main session.
  - **DeepSeek Desktop (`dsh`)**: Generates a zero-dependency read-only Cordis observer plugin (`~/.dsh/plugins/code-buddy-agent-monitor.mjs`) registered via a marked block in `~/.dsh/cordis.patch.yml` (honoring `DSH_HOME`), forwarding `session/event` milestones (`user/message`, `session/title`, `turn/start`, `tool/call`, `approval/asked`, `approval/decided`, `tool/result`, `turn/end`) while filtering delegated subagents (`delegationDepth > 0`).
  - **Desktop 2 Plugin `v1.2.0` & Firmware Runtime**: Added crisp 24×24 1bpp `claude.png` (8-ray starburst) and `dsh.png` (whale silhouette) icons, updated the 5-icon empty/offline layout, updated embedded `default_desktop2_n4p.h` for automatic upgrade on firmware flash, added `Claude` / `DSH` counts in `Note4DesktopPlugin::RebuildAgentSummaryVarsLocked()`, and synced `prototype/desktop2_agent.html` and documentation.

### Changed
- **Once-Per-Day Online Quote Caching**: Optimized the Desktop 1 daily quote (`online_quote`) data source in firmware (`note4_quote_client` & `Note4DesktopPlugin::Sync`) to reuse RAM + NVS cache (`quote_v2`) across periodic weather syncs, weather/location CLI refreshes, retries, and same-day reboots, performing at most one network request per local calendar day (`CST-8`) with a 24h monotonic fallback when the system clock is not yet synced.

## [0.5.5] - 2026-12-02

### Added
- **Desktop 2 Status Badge Icons & Automatic Factory Upgrade**: Added 5 crisp 10×10 1bpp status icons (`st_approval`, `st_confirm`, `st_error`, `st_running`, `st_done`) bundled in `desktop2_agent` (`v1.1.0`), extended the firmware `pill` draw op with leading icon + automatic foreground inversion (`icon` / `icon_var` / `icon_prefix`), and added semver auto-upgrade in `Note4PluginManager::Init()` so flashing newer firmware automatically upgrades older factory Desktop 2 slots in SPIFFS.
- **Gated Charging LED Indicator & Floating Volume Overlay**: Added gated charging LED indication in `zectrix_board` and an on-screen floating volume overlay in `note4_settings_ui`.

### Changed
- **Desktop 2 Filled `Done` Badge & Prototype/Docs Alignment**: Changed the `已完成` (`done`) status pill to a solid inverted badge (`✓ 已完成`, matching `待审批` / `待确认` / `异常中断`) across firmware, CLI (`code-buddy agent serve`), and `prototype/desktop2_agent.html`; kept `执行中` (`running`) as an outlined `▶ 执行中` pill; adjusted title truncation width (`max_w: 266`) to keep clean spacing; updated prototype elapsed timers to the compact `1h2m3s` / `3m10s` / `42s` format; and refreshed the Desktop 2 screenshots and descriptions in `README.md` and `README_zh.md`.

### Fixed
- **Codex Desktop Phantom Task Filtering**: Filtered Codex Desktop internal background sessions lacking both user prompt and working directory, as well as empty prompts or literal `"Codex 任务"` placeholder titles, in `code-buddy agent serve`.

## [0.5.4] - 2026-12-02

### Added
- **Persistent BLE Session Daemon (`code-buddy ble-daemon`)**: Keeps the BLE GATT connection active across CLI invocations so `status`, `logs`, `info`, `desktop`, `stream`, and `agent serve` share a single link without re-scanning; disconnects immediately on `code-buddy disconnect` or automatically after 3 minutes of inactivity (`CODE_BUDDY_BLE_IDLE_SECS`), pausing the idle timer while log streams are active.
- **QWeather Ed25519 JWT Weather Auth**: Added native RFC 8032 EdDSA JWT authentication (`iss`/`sub`/`kid`/`iat`/`exp`) with transparent PSRAM-backed gzip decompression in firmware, paired with `code-buddy weather set/status/clear` CLI commands (supporting PKCS#8 Ed25519 PEM keys) and inactive-by-default gating until configured.
- **Internal / Synthetic Agent Hook Filtering**: Filtered app-generated and non-user hook sessions across Codex Desktop (e.g. post-turn `"This is an app-generated request for a suggested..."` and ephemeral title generators), ZCode (compaction `SessionStart`, subagents, `warmup`), and Antigravity (subagents, system wakeup messages, bare `SessionStart`), with dimmed `SKIP` logs in `agent serve`.
- Documented `code-buddy agent` subcommands and BLE keep-alive behavior in `cli/README.md`.

### Changed
- **Aggressive ESP32-S3 Internal SRAM Optimization**: Routed general allocations, BSS segments, `Note4Canvas`, `LogHub`, EPD batch buffer, Wi-Fi/LWIP, NimBLE host pools, and non-flash task stacks (`note4_cli_usb`, `note4_cli_ble`, `httpd`, `nimble_host`) to 8MB PSRAM; trimmed Wi-Fi/BLE/IRAM/mbedTLS and added an on-demand 10s idle-reaped internal-SRAM RPC worker (`note4_rpc`) with a RAM-only fast path — cutting internal SRAM usage from 69% to 34% under Wi-Fi + BLE + refresh load.
- **Desktop 2 Compact Elapsed Timers**: Formatted live task durations as `5s`, `4m10s`, and `1h3m2s` instead of `MM:SS` while keeping the 15s local e-paper partial refresh cadence.
- **BLE Discovery & Status Latency Reporting**: Added adapter `PoweredOn` readiness wait, two-phase early-exit BLE scan (128-bit service UUID hardware filter + unfiltered fallback), and GATT connect retry; `code-buddy status` now reports pure RPC round-trip latency and persistent BLE session remaining idle time.

### Fixed
- **Battery Percentage Stability**: Added `battery_estimator` in `zectrix_board` to smooth ADC readings and prevent battery percentage rebound during discharge.
- **CLI `agent` Subcommand Flag Collision**: Renamed `agent init/serve/emit` hub flags from `--host`/`--port` to `--hub-host`/`--hub-port` to resolve `clap` panic against global `--host`/`--port` device overrides, and added `Cli::command().debug_assert()` test coverage.
- **Wi-Fi Initialization & Network Sync Resilience**: Fixed `WIFI_AUTH_WPA2_PSK` threshold and PMF config, surfaced real Wi-Fi driver errors/disconnect reason codes in CLI RPC, raised `refresh`/`weather` RPC timeout to 45s, fixed HTTPS Date fallback URL, gave `online_quote` an independent timeout budget, and cached AQI 403 skips per host.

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

[0.5.7]: https://github.com/morrle/code-buddy/compare/v0.5.6...v0.5.7
[0.5.6]: https://github.com/morrle/code-buddy/compare/v0.5.5...v0.5.6
[0.5.5]: https://github.com/morrle/code-buddy/compare/v0.5.4...v0.5.5
[0.5.4]: https://github.com/morrle/code-buddy/compare/v0.5.3...v0.5.4
[0.5.3]: https://github.com/morrle/code-buddy/compare/v0.5.2...v0.5.3
[0.5.2]: https://github.com/morrle/code-buddy/compare/v0.51...v0.5.2
[0.5.1]: https://github.com/morrle/code-buddy/compare/v0.5.0...v0.51
[0.5.0]: https://github.com/morrle/code-buddy/releases/tag/v0.5.0
