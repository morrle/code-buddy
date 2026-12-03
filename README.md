<div align="center">

# code-buddy

**An open-source, plugin-driven ESP32-S3 e-paper desk companion firmware & ecosystem**

[![ESP-IDF](https://img.shields.io/badge/ESP--IDF-v5.5-E7352C?logo=espressif&logoColor=white)](https://docs.espressif.com/projects/esp-idf/en/v5.5/)
[![Target](https://img.shields.io/badge/Target-ESP32--S3-007ACC)](https://www.espressif.com/en/products/socs/esp32-s3)
[![Display](https://img.shields.io/badge/Display-4.2%22%20400%C3%97300%20E--Paper-222222)](#hardware-specifications)
[![Plugin Format](https://img.shields.io/badge/Plugins-.n4p%20Single--File-2EA44F)](./plugins/README.md)
[![Changelog](https://img.shields.io/badge/Changelog-Keep%20a%20Changelog-E05735)](./CHANGELOG.md)

**English** | [简体中文](./README_zh.md)

</div>

---

**code-buddy** is a custom, low-power firmware and desktop plugin platform designed for the **Zectrix Note 4** (`ESP32-S3` + 4.2" `400×300` monochrome `SSD2683` e-paper display). It turns your e-paper desk device into a customizable developer companion with hot-swappable single-file desktop plugins (`.n4p`), a permanent real-time terminal / system-monitor Minus-One screen, resilient background network synchronization, and voice chimes.

> **Companion CLI Included**: See [`cli/`](./cli/README.md) for the cross-platform Rust CLI (`code-buddy`) supporting BLE, Wi-Fi (mDNS + HTTP/WebSocket), and USB-Serial/JTAG to stream logs/text to the Minus-One screen, run the **Multi-Agent Hooks Hub** for Desktop 2, manage `.n4p` desktop plugins, configure Wi-Fi/location, and back up firmware.

---

## Desktops Overview & Previews

code-buddy decouples desktop screens into hot-swappable single-file `.n4p` plugins. Out of the box, two flagship desktops cover daily desk utility and real-time AI coding agent monitoring:

### Desktop 1 — Weather & Clock Dashboard (`desktop1_weather.n4p`)

The default daily standby desktop (~3.5 KB `.n4p`), designed for distraction-free glanceability and **multi-day battery standby**:

- **Crisp Time & Lunar Calendar**: High-contrast 62px clock (`12h`/`24h`), date, weekday, and 1900–2099 Chinese lunar calendar (toggleable in Settings), backed by `PCF8563` RTC + SNTP/HTTPS time sync.
- **Live Weather, AQI & 3-Day Forecast**: Current temperature, humidity, WMO weather icon, inverted AQI quality badge (`优`/`良`/…), and 3-day outlook via Open-Meteo (with NVS offline cache).
- **Daily Quote & Hourly Chimes**: Online daily quote (`Hitokoto` / `Jinrishici`) and optional Mandarin hourly voice chimes via on-demand powered `ES8311` codec (auto-shuts down I2S/PA immediately after speaking).
- **Multi-Day Battery Standby**: Combines ESP32-S3 DFS (`160→40 MHz`), FreeRTOS tickless automatic light sleep (automatically paused while USB is connected), BLE modem sleep (`+3 dBm`), on-demand Wi-Fi (`esp_wifi_stop` between syncs), and shadow-diffed partial refreshes.

<p align="center">
  <img src="./docs/images/desktop1_weather.png" alt="Desktop 1 - Weather & Clock Dashboard on Zectrix Note 4" width="600" />
</p>

### Desktop 2 — Multi-Agent Task Board (`desktop2_agent.n4p`)

A dedicated real-time monitor for AI coding agents running on your computer, turning the e-paper display into an always-visible **Agent Mission Control**:

- **Multi-Agent Unified Monitoring**: Simultaneously tracks concurrent tasks from **Codex (Desktop / CLI)**, **Antigravity (AGY)**, **ZCode CLI**, **Claude Desktop / Code**, and **DeepSeek Desktop (`dsh`)** via non-destructive Hooks / Cordis observer plugins (`code-buddy agent init --all`) aggregated by a lightweight local Hub (`code-buddy agent serve`) and pushed over **Wi-Fi / BLE / USB**.
- **High-Contrast 1bpp Priority Alerting**: Urgent tasks automatically sort to the top with unmistakable visual cues so you immediately notice when an agent needs your attention:
  - **Approval (`待审批`)**: Solid 4px left alert bar + inverted lock pill + top `! 需处理 N` summary badge when an agent requests permission (e.g. shell command / git push).
  - **Confirm (`待确认`)**: Solid 4px left alert bar + inverted `? 待确认` pill when the LLM asks a clarifying question waiting for your reply.
  - **Error (`异常中断`)**: Dashed left alert bar + inverted `× 异常中断` pill on tool failures, cancellations, or upstream errors.
  - **Running (`执行中`)**: Outlined `▶ 执行中` pill showing live step details and an on-device **15s local elapsed timer (`1h2m3s` / `3m10s` / `42s`)** that ticks without spamming network pushes.
  - **Done (`已完成`)**: Inverted `✓ 已完成` pill; automatically pruned when total tasks exceed 12, or cleared anytime with a **double-click on `OK`** (synced back to the local Hub).
- **Multi-Page Pagination & Smart Truncation**: Displays 4 tasks per page (up to 16 tasks / 4 pages). Short-press `UP` / `DOWN` to flip pages (`1/3`), with UTF-8 pixel-width truncation (`...`) preventing any overlap with status pills or timers.
- **Built for Continuous Long Runs**: Uses PSRAM-backed buffers + external mbedTLS allocation, automatic Wi-Fi exponential-backoff reconnect in `always_on` mode, 800ms push coalescing, and shadow-diffed EPD skip so idle heartbeats never cause unnecessary screen flashes.

<p align="center">
  <img src="./docs/images/desktop2_agent.png" alt="Desktop 2 - Multi-Agent Task Board (Urgent Alerts & Pagination)" width="600" />
  <br />
  <em>Multi-agent alerts, error states, running progress, and 3-page pagination (Codex · Antigravity · ZCode)</em>
</p>

<p align="center">
  <img src="./docs/images/desktop2_agent_running.png" alt="Desktop 2 - Multi-Agent Task Board (All Running)" width="600" />
  <br />
  <em>All-running live monitoring view with per-agent counts and local elapsed timers</em>
</p>

**Quick start for Desktop 2 (Agent Monitoring):**

```bash
# 1. Initialize Hooks/Plugins for Codex / Antigravity / ZCode / Claude / DSH (non-destructive, creates .bak)
code-buddy agent init --all

# 2. Start the local Agent Hub & push live task status to Note 4 (add --demo to preview 10 sample tasks)
code-buddy agent serve
```

---

## Features

- **Decoupled Single-File Desktop Plugins (`.n4p`)**
  - Desktop pages are completely decoupled from the base firmware. Develop a desktop as a single `manifest.json` (or split `layout.json`, `data_sources.json`, and `assets/*.png`) and pack it into a single `.n4p` file via `plugins/tools/pack_plugin.py`.
  - Ships with **Desktop 1 (`desktop1_weather.n4p`, ~3.5 KB)** and **Desktop 2 (`desktop2_agent.n4p`)** for live multi-agent task monitoring.
  - Supports both pull-based `http_json` data sources and real-time CLI push (`desktop.push_data`) with paginated items and local ticking timers — **no firmware recompilation required**.
- **Transactional Plugin Updates & Automatic Rollback**
  - Up to 8 desktop slots stored on the 5.875 MB SPIFFS `assets` partition (`/storage/slot_<N>.n4p`).
  - Every add/replace validates the `N4P1` header, API version, IEEE CRC32, JSON schema, and asset bounds, then performs an **in-memory dry-run render** before touching flash.
  - Uses two-phase `.tmp` write + readback verification + `.bak` atomic swap; any failure or mid-write power loss automatically rolls back to the previous healthy desktop.
- **Permanent Minus-One Screen (System Monitor & Live Stream Viewer)**
  - Pinned in the base firmware (non-replaceable by plugins) and accessible by pressing `UP` from Desktop 1.
  - Idle mode displays live horizontal progress bars for **CPU, RAM, Flash Storage, and Battery** (refreshes every 5s *only* while visible to save power).
  - Automatically switches to a real-time UTF-8 text/log viewer when a CLI stream connects, rejecting non-text/binary payloads with `ESP_ERR_INVALID_ARG`.
- **Crisp E-Paper UI & Full On-Device Settings**
  - Pixel-aligned 1bpp bitmap typography (including 3,900-glyph CJK fonts & global bold toggle) and high-contrast top status bar (`>_` CLI indicator, `BLE` badge, Wi-Fi signal bars, network alert pill, battery capsule).
  - Built-in Settings menu covering **Audio** (volume & lazy-powered `ES8311` Mandarin hourly voice chimes), **Display**, **Time & Weather**, **Network Sync**, **System Maintenance**, and **About**.
- **Resilient Unified Sync Engine**
  - `Note4SyncManager` orchestrates SNTP + HTTPS `Date` fallback time sync (`PCF8563` RTC) alongside plugin data providers.
  - Automatically pauses periodic background sync when Wi-Fi disconnects and retries degraded connections with a `5s → 10s → 15s` backoff before surfacing a top-bar network alert.

---

## Repository Structure

```text
code-buddy/
├── VERSION                                # Single source of truth for firmware & CLI version
├── CHANGELOG.md                           # Release history (English, Keep a Changelog 1.1.0)
├── CHANGELOG_zh.md                        # Release history (简体中文)
├── README.md                              # Project documentation (English)
├── README_zh.md                           # Project documentation (简体中文)
├── scripts/                               # Release & changelog automation (`release.py`, `extract_changelog.py`)
├── env.sh                                 # Optional helper to activate a local ESP-IDF v5.5 toolchain
├── firmware/                              # ESP-IDF v5.5 custom firmware (ESP32-S3)
│   ├── CMakeLists.txt
│   ├── partitions.csv                     # 16MB Flash layout (dual 5MB OTA + 5.875MB SPIFFS assets)
│   ├── sdkconfig.defaults                 # Default ESP32-S3 + 8MB Octal PSRAM + 16MB Quad Flash config
│   ├── main/                              # App bootstrap, event loop & system metrics collector
│   ├── components/
│   │   ├── zectrix_epd/                   # SSD2683 400×300 1bpp/4bpp e-paper driver
│   │   ├── zectrix_board/                 # Buttons, PCF8563 RTC, battery ADC, VBAT latch, ES8311 codec
│   │   ├── note4_config/                  # NVS persistent configuration store
│   │   ├── note4_audio/                   # ES8311 chime player & IMA-ADPCM hourly voice assets
│   │   ├── note4_ui/                      # 1bpp canvas, fonts, lunar calendar, status bar, Minus-One, Settings
│   │   ├── note4_net/                     # Wi-Fi manager, SNTP/HTTPS time sync, weather/quote & sync manager
│   │   ├── note4_plugins/                 # .n4p binary format, declarative runtime & transactional manager
│   │   ├── note4_cli/                     # USB @CB1:, Wi-Fi HTTP/WS + mDNS, BLE GATT RPC server
│   │   └── esp_codec_dev/                 # Vendored ES8311 codec driver dependency
│   └── tools/
│       ├── generate_ui_assets.py          # Bitmap font & weather icon generator
│       └── generate_voice_assets.py       # Hourly voice IMA-ADPCM asset generator
├── cli/                                   # Companion Rust CLI (macOS & Windows, BLE/Wi-Fi/USB)
├── plugins/                               # Standalone desktop plugin workspace
│   ├── README.md                          # Plugin authoring, packaging & rollback guide
│   ├── desktop1_weather/                  # Default Desktop 1 source (manifest.json)
│   ├── desktop2_agent/                    # Desktop 2 Multi-Agent Task Board source & 1bpp icons
│   ├── dist/                              # Packaged single-file .n4p plugins (desktop1 & desktop2)
│   └── tools/pack_plugin.py               # Multi-file -> single .n4p packager & verifier
├── docs/images/                           # Device & desktop preview screenshots
└── prototype/
    ├── desktop1.html                      # Interactive 400×300 Desktop 1 layout prototype
    └── desktop2_agent.html                # Interactive 400×300 Desktop 2 Agent Task Board prototype
```

---

## Hardware Specifications

Built for **Zectrix Note 4** (`ESP32-S3 QFN56`):

| Component | Specification |
| :--- | :--- |
| **SoC** | ESP32-S3 Dual-Core 240 MHz, Wi-Fi + BLE 5 |
| **Memory / Storage** | 8 MB Octal PSRAM, 16 MB Quad SPI Flash (`DIO`, 80 MHz) |
| **Display** | 4.2" `400×300` Monochrome E-Paper (`SSD2683`, SPI, 1bpp full/partial + 4bpp grayscale) |
| **USB Interface** | Native USB-Serial/JTAG (`VID 0x303A`, `PID 0x1001`) |
| **RTC / Audio** | `PCF8563` I2C RTC (`0x51`) with wake interrupt; `ES8311` I2C/I2S audio codec |

### Key GPIO Pinout

| Function | GPIO / Bus | Notes |
| :--- | :--- | :--- |
| **Buttons (`OK` / `UP` / `DOWN`)** | `GPIO0` / `GPIO39` / `GPIO18` | Active-low; `DOWN` doubles as power key |
| **Battery Power Latch** | `GPIO17` | Hold high to stay powered on battery |
| **Status LED** | `GPIO3` | Active-low indicator |
| **I2C Bus (`SDA` / `SCL`)** | `GPIO47` / `GPIO48` | `PCF8563` (`0x51`), `ES8311`, NFC (`0x55`) |
| **Auxiliary I2C/Audio Rail** | `GPIO42` | Powered on demand for I2C/audio stability |
| **RTC Wake Interrupt** | `GPIO5` | `PCF8563` alarm wake-up |
| **Charge Status (`CHG` / `DONE`)** | `GPIO2` / `GPIO1` | Active-low charging + ADC voltage sense |

### Flash Partition Layout (`16 MB`)

| Partition | Type / Subtype | Offset | Size | Purpose |
| :--- | :--- | :--- | :--- | :--- |
| `nvs` | `data` / `nvs` | `0x009000` | 24 KB | Device settings & sync caches |
| `phy_init` | `data` / `phy` | `0x00F000` | 4 KB | RF calibration |
| `otadata` | `data` / `ota` | `0x010000` | 8 KB | Active OTA slot metadata |
| `ota_0` | `app` / `ota_0` | `0x020000` | 5.0 MB | Firmware slot A |
| `ota_1` | `app` / `ota_1` | `0x520000` | 5.0 MB | Firmware slot B |
| `assets` | `data` / `spiffs` | `0xA20000` | 5.875 MB | Persisted `.n4p` desktop plugins (`/storage`) |

---

## Controls & Navigation

| Context | Action | Behavior |
| :--- | :--- | :--- |
| **Global** | **Long press `UP + DOWN` (3.0s)** | Safe shutdown (clear e-paper display & cut battery latch) |
| **Desktops** | **Long press `OK` (1.5s)** | Open on-device **Settings** menu |
| **Desktop 1** | **Long press `UP` (1.5s)** | Enter permanent **Minus-One Screen** (System Monitor / Live Stream) |
| **Minus-One Screen** | **Long press `DOWN` (1.5s)** | Return to Desktop 1 |
| **Minus-One Screen** | Short press `OK` | Clear active CLI text stream & return to System Monitor |
| **Desktops** | **Long press `UP` / `DOWN` (1.5s)** | Switch between installed `.n4p` desktop slots |
| **Desktops** | Short press `UP` / `DOWN` | In-desktop paging / selection (e.g. turn task pages `1/3` on Desktop 2) |
| **Desktops** | Short press `OK` | Trigger manual network sync & full screen refresh |
| **Desktops** | **Double-click `OK`** | In-desktop quick action (e.g. clear completed Agent tasks on Desktop 2) |
| **Settings** | Short press `UP` / `DOWN` | Move cursor / adjust value |
| **Settings** | Short press `OK` | Enter submenu / toggle / confirm action |
| **Settings** | **Long press `UP` or `OK` (1.5s)** | Go back to parent menu (or exit Settings from root) |

---

## Quick Start

### Prerequisites

- [ESP-IDF v5.5](https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32s3/get-started/) (`xtensa-esp32s3` toolchain)
- Python 3.10+ with `Pillow` (optional, only needed when packing custom PNG icons or regenerating bitmap fonts)

### Build & Flash Firmware

```bash
# 1. Activate your ESP-IDF v5.5 environment
. $IDF_PATH/export.sh
# (Or if using a project-local toolchain under ./tools/, run: source env.sh)

# 2. Build the firmware
cd firmware
idf.py set-target esp32s3
idf.py build

# 3. Flash and open serial monitor (replace <PORT> with e.g. /dev/cu.usbmodemXXXX or /dev/ttyACM0)
idf.py -p <PORT> flash monitor
```

> **Tip**: Always back up your factory flash image before flashing custom firmware onto a device for the first time.

---

## Developing Desktop Plugins (`.n4p`)

Create a folder with `manifest.json` (and optional `layout.json`, `data_sources.json`, `assets/*.png`), then bundle it into a single `.n4p` file:

```bash
# Pack a plugin directory into a single .n4p package
python3 plugins/tools/pack_plugin.py plugins/desktop1_weather -o plugins/dist/desktop1_weather.n4p

# Verify header magic, runtime API version, CRC32 & JSON schema
python3 plugins/tools/pack_plugin.py --verify plugins/dist/desktop1_weather.n4p
```

See [plugins/README.md](./plugins/README.md) for the complete schema, supported draw ops, template variables, `http_json` extractors, and rollback guarantees.

---

## Roadmap

- [x] Custom ESP32-S3 base firmware (`SSD2683` e-paper, `PCF8563` RTC, `ES8311` audio, buttons)
- [x] Style-3 high-contrast status bar & full on-device Settings UI
- [x] Unified resilient network sync (`SNTP` + weather + online quotes + 3-attempt backoff)
- [x] Permanent Minus-One Screen (system gauges + UTF-8 live text stream viewer)
- [x] Single-file `.n4p` desktop plugin runtime & transactional rollback manager
- [x] Companion Rust CLI subproject (push/replace `.n4p` plugins, live log/WebSocket/HTTP text streaming, device diagnostics over BLE/Wi-Fi/USB)
- [x] Desktop 2 Multi-Agent Task Board (`desktop2_agent.n4p`) + CLI Hooks Hub for Codex, Antigravity, ZCode, Claude Desktop / Code & DeepSeek Desktop (`dsh`)
- [x] Multi-day standby power & long-run stability hardening (tickless light sleep, BLE modem sleep, PSRAM TLS offload, shadow-diff EPD skip, Wi-Fi auto-reconnect)
- [ ] Additional community desktop plugins (Pomodoro, GitHub/CI monitor, Calendar/Todo)
- [ ] Over-the-Air (OTA) firmware updates

---

## Versioning & Releases

- **Single Source of Truth**: The project version is declared once in the root [`VERSION`](./VERSION) file (SemVer `MAJOR.MINOR.PATCH`). ESP-IDF CMake (`firmware/CMakeLists.txt` -> `note4_version.h`) and Cargo (`cli/build.rs` -> `CB_APP_VERSION`) both read it automatically at build time.
- **Changelog**: All notable changes are recorded in [`CHANGELOG.md`](./CHANGELOG.md) following [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).
- **Release Workflow**:
  ```bash
  # 1. Bump VERSION, sync cli/Cargo.toml + Cargo.lock, and insert a new release section in CHANGELOG.md / CHANGELOG_zh.md
  python3 scripts/release.py bump 0.5.2

  # 2. Review CHANGELOG.md and commit the release preparation
  git commit -am "chore(release): prepare v0.5.2"

  # 3. Create an annotated git tag populated with the release notes from CHANGELOG.md
  python3 scripts/release.py tag

  # 4. Push commit & tag (GitHub Actions builds firmware/CLI and publishes the GitHub Release with notes from CHANGELOG.md)
  git push origin main && git push origin v0.5.2
  ```

---

## Contributing

Issues, plugin contributions, and pull requests are welcome! When contributing a new desktop plugin, please verify it with `pack_plugin.py --verify` and include a 400×300 preview screenshot if applicable.
