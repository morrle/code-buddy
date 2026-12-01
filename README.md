<div align="center">

# code-buddy

**An open-source, plugin-driven ESP32-S3 e-paper desk companion firmware & ecosystem**

[![ESP-IDF](https://img.shields.io/badge/ESP--IDF-v5.5-E7352C?logo=espressif&logoColor=white)](https://docs.espressif.com/projects/esp-idf/en/v5.5/)
[![Target](https://img.shields.io/badge/Target-ESP32--S3-007ACC)](https://www.espressif.com/en/products/socs/esp32-s3)
[![Display](https://img.shields.io/badge/Display-4.2%22%20400%C3%97300%20E--Paper-222222)](#hardware-specifications)
[![Plugin Format](https://img.shields.io/badge/Plugins-.n4p%20Single--File-2EA44F)](./plugins/README.md)

**English** | [简体中文](./README_zh.md)

</div>

---

**code-buddy** is a custom, low-power firmware and desktop plugin platform designed for the **Zectrix Note 4** (`ESP32-S3` + 4.2" `400×300` monochrome `SSD2683` e-paper display). It turns your e-paper desk device into a customizable developer companion with hot-swappable single-file desktop plugins (`.n4p`), a permanent real-time terminal / system-monitor Minus-One screen, resilient background network synchronization, and voice chimes.

> **Companion CLI Included**: See [`cli/`](./cli/README.md) for the cross-platform Rust CLI (`code-buddy`) supporting BLE, Wi-Fi (mDNS + HTTP/WebSocket), and USB-Serial/JTAG to stream logs/text to the Minus-One screen, manage `.n4p` desktop plugins, configure Wi-Fi/location, and back up firmware.

---

## Features

- **Decoupled Single-File Desktop Plugins (`.n4p`)**
  - Desktop pages are completely decoupled from the base firmware. Develop a desktop as a single `manifest.json` (or split `layout.json`, `data_sources.json`, and `assets/*.png`) and pack it into a single `.n4p` file via `plugins/tools/pack_plugin.py`.
  - Ships with **Desktop 1 (`desktop1_weather.n4p`, ~3.5 KB)**: crisp 62px clock (12h/24h), 1900–2099 Chinese lunar calendar, Open-Meteo live weather & AQI badge, 3-day forecast, and online daily quote.
  - Supports generic `http_json` data sources so new desktops can fetch arbitrary REST APIs without recompiling firmware.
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
├── README.md                              # Project documentation (English)
├── README_zh.md                           # Project documentation (简体中文)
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
│   ├── desktop1_weather/                  # Default Desktop 1 plugin source (manifest.json)
│   ├── dist/desktop1_weather.n4p          # Packaged single-file Desktop 1 plugin
│   └── tools/pack_plugin.py               # Multi-file -> single .n4p packager & verifier
└── prototype/
    └── desktop1.html                      # Interactive 400×300 Desktop 1 layout prototype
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
| **Desktop 1** | Short press `UP` | Enter permanent **Minus-One Screen** (System Monitor / Live Stream) |
| **Minus-One Screen** | Short press `DOWN` | Return to Desktop 1 |
| **Desktops** | Short press `UP` / `DOWN` | Switch between installed `.n4p` desktop slots |
| **Desktops** | Short press `OK` | Open **Settings** menu |
| **Settings** | Short press `UP` / `DOWN` | Move cursor / adjust value |
| **Settings** | Short press `OK` | Enter submenu / toggle / confirm action |
| **Settings** | **Long press `UP` (1.0s)** | Go back to parent menu (or exit Settings from root) |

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
- [ ] Additional community desktop plugins (Pomodoro, GitHub/CI monitor, Calendar/Todo)
- [ ] Over-the-Air (OTA) firmware updates

---

## Contributing

Issues, plugin contributions, and pull requests are welcome! When contributing a new desktop plugin, please verify it with `pack_plugin.py --verify` and include a 400×300 preview screenshot if applicable.
