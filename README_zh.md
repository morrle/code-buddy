<div align="center">

# code-buddy

**开源、插件化驱动的 ESP32-S3 墨水屏桌面搭子固件与生态**

[![ESP-IDF](https://img.shields.io/badge/ESP--IDF-v5.5-E7352C?logo=espressif&logoColor=white)](https://docs.espressif.com/projects/esp-idf/en/v5.5/)
[![Target](https://img.shields.io/badge/Target-ESP32--S3-007ACC)](https://www.espressif.com/en/products/socs/esp32-s3)
[![Display](https://img.shields.io/badge/Display-4.2%22%20400%C3%97300%20E--Paper-222222)](#硬件规格)
[![Plugin Format](https://img.shields.io/badge/Plugins-.n4p%20%E5%8D%95%E6%96%87%E4%BB%B6%E6%8F%92%E4%BB%B6-2EA44F)](./plugins/README.md)

[English](./README.md) | **简体中文**

</div>

---

**code-buddy** 是一套面向 **Zectrix Note 4**（`ESP32-S3` + 4.2 英寸 `400×300` 黑白 `SSD2683` 墨水屏）打造的低功耗开源固件与桌面插件平台。它将桌面墨水屏设备变成可自由定制的开发者桌面伴侣，支持单文件热插拔桌面插件（`.n4p`）、永久保留的负一屏（系统监控 / 实时文本流终端）、弱网自动重试同步与整点语音播报。

> **已内置 Rust 配套 CLI**：详见 [`cli/`](./cli/README.md)，支持蓝牙 BLE、Wi-Fi（mDNS + HTTP/WebSocket）与 USB 串口三通道连接，可向负一屏推流、管理 `.n4p` 桌面插件、远程配网/定位及备份固件。

---

## 核心特性

- **与固件低耦合的单文件桌面插件（`.n4p`）**
  - 所有桌面页面与基础固件彻底解耦：既可用单个 `manifest.json` 编写，也可按多文件（`manifest.json` + `layout.json` + `data_sources.json` + `assets/*.png`）组织，再通过 `plugins/tools/pack_plugin.py` 打包为单个 `.n4p` 文件。
  - 默认内置**桌面 1（`desktop1_weather.n4p`，仅 ~3.5 KB）**：62px 清晰时钟（12/24 小时制）、1900–2099 农历、Open-Meteo 实时天气与 AQI 徽标、未来三日预报及联网今日谨言。
  - 内置通用 `http_json` 数据源能力，新桌面可直接接入任意 REST JSON 接口，**无需重新编译固件**。
- **事务式新增/替换与失败自动回退**
  - 在 5.875 MB SPIFFS `assets` 分区（`/storage/slot_<N>.n4p`）中支持最多 8 个桌面槽位。
  - 每次新增或替换都会严格校验 `N4P1` 头魔数、API 版本、整包 IEEE CRC32、JSON 结构及图标边界，并在独立内存画布上完成**沙盒试渲染**后才会落盘。
  - 采用 `.tmp` 写入 + 逐字节读回校验 + `.bak` 原子切换两阶段提交；任意环节失败或切换中途掉电，重启自动回退至原健康桌面。
- **永久保留负一屏（系统监控 & 实时文本流）**
  - 固定在基础固件中（不可被桌面插件覆盖），在桌面 1 按 `UP` 键进入。
  - 空闲未接入流时以横向进度条展示 **CPU、内存、存储空间、电池电量**（仅在显示该页时每 5 秒刷新，切出后零后台刷新功耗）。
  - CLI 接入有效 UTF-8 文本流时自动切换为实时终端视图，自动拒绝非文本/二进制流（返回 `ESP_ERR_INVALID_ARG`）。
- **高对比度墨水屏 UI 与完整设备端设置**
  - 像素对齐 1bpp 位图字体（内置 3,900 常用汉字字库，支持全局粗体切换），顶部状态栏内置高清晰 `>_` CLI 连接徽标、`BLE` 徽标、Wi-Fi 信号柱、网络异常提示及电量胶囊。
  - 完整设置菜单：声音提醒（音量 & 按需供电 `ES8311` 中文整点语音播报）、页面显示、时间天气、网络同步、系统维护与关于。
- **稳健的统一网络同步框架**
  - `Note4SyncManager` 统一调度 SNTP + HTTPS `Date` 回退校时（写入 `PCF8563` RTC）与各插件数据源。
  - Wi-Fi 断开时自动暂停后台定时同步；弱网环境采用 `5s → 10s → 15s` 三次退避重试，最终失败则在顶部状态栏给出明确异常提示。

---

## 目录结构

```text
code-buddy/
├── README.md                              # 项目说明文档（英文）
├── README_zh.md                           # 项目说明文档（简体中文）
├── env.sh                                 # 本地 ESP-IDF v5.5 工具链激活脚本（可选）
├── firmware/                              # ESP-IDF v5.5 自定义固件工程（ESP32-S3）
│   ├── CMakeLists.txt
│   ├── partitions.csv                     # 16MB 分区表（双 5MB OTA + 5.875MB SPIFFS 插件区）
│   ├── sdkconfig.defaults                 # ESP32-S3 + 8MB Octal PSRAM + 16MB Quad Flash 默认配置
│   ├── main/                              # 主入口、事件循环与系统资源采集
│   ├── components/
│   │   ├── zectrix_epd/                   # SSD2683 400×300 1bpp/4bpp 墨水屏驱动
│   │   ├── zectrix_board/                 # 按键、PCF8563 RTC、电量检测、VBAT 自锁、ES8311 音频
│   │   ├── note4_config/                  # NVS 持久化配置管理
│   │   ├── note4_audio/                   # ES8311 整点播报播放器与 IMA-ADPCM 语音资源
│   │   ├── note4_ui/                      # 1bpp 画布、位图字库、农历、状态栏、负一屏、设置页
│   │   ├── note4_net/                     # Wi-Fi 管理、SNTP/HTTPS 校时、天气/谨言与统一同步管理
│   │   ├── note4_plugins/                 # .n4p 格式定义、声明式插件运行时与事务管理器
│   │   ├── note4_cli/                     # USB @CB1:、Wi-Fi HTTP/WS + mDNS、BLE GATT RPC 服务端
│   │   └── esp_codec_dev/                 # 内置 ES8311 音频编解码驱动组件
│   └── tools/
│       ├── generate_ui_assets.py          # 位图字库与天气图标生成脚本
│       └── generate_voice_assets.py       # 整点语音 IMA-ADPCM 资源生成脚本
├── cli/                                   # Rust 配套命令行工具（macOS & Windows，BLE/Wi-Fi/USB）
├── plugins/                               # 独立桌面插件工作区
│   ├── README.md                          # 插件编写、打包与回退机制说明
│   ├── desktop1_weather/                  # 默认桌面 1 源码（manifest.json）
│   ├── dist/desktop1_weather.n4p          # 打包产物（单文件桌面 1 插件）
│   └── tools/pack_plugin.py               # 多文件 -> 单文件 .n4p 打包与校验工具
└── prototype/
    └── desktop1.html                      # 400×300 桌面 1 交互式 HTML 原型
```

---

## 硬件规格

基于 **Zectrix Note 4**（`ESP32-S3 QFN56`）：

| 模块 | 规格 |
| :--- | :--- |
| **主控芯片** | ESP32-S3 双核 240 MHz，Wi-Fi + BLE 5 |
| **内存 / 存储** | 8 MB Octal PSRAM，16 MB Quad SPI Flash（`DIO`，80 MHz） |
| **显示屏** | 4.2 英寸 `400×300` 黑白墨水屏（`SSD2683`，SPI，支持 1bpp 全刷/局刷与 4bpp 灰度） |
| **USB 接口** | 原生 USB-Serial/JTAG（`VID 0x303A`，`PID 0x1001`） |
| **RTC / 音频** | `PCF8563` I2C RTC（`0x51`，支持定时中断唤醒）；`ES8311` I2C/I2S 音频编解码器 |

### 关键硬件引脚

| 功能 | GPIO / 总线 | 说明 |
| :--- | :--- | :--- |
| **实体按键（`OK` / `UP` / `DOWN`）** | `GPIO0` / `GPIO39` / `GPIO18` | 低电平有效；`DOWN` 兼作电源键 |
| **电池供电自锁** | `GPIO17` | 拉高保持电池供电 |
| **电源指示灯** | `GPIO3` | 低电平点亮 |
| **I2C 总线（`SDA` / `SCL`）** | `GPIO47` / `GPIO48` | 挂载 `PCF8563`（`0x51`）、`ES8311`、NFC（`0x55`） |
| **辅助 I2C / 音频电源轨** | `GPIO42` | 按需上电，保证低功耗与 I2C 稳定 |
| **RTC 唤醒中断** | `GPIO5` | `PCF8563` 定时闹钟唤醒 |
| **充电检测（`CHG` / `DONE`）** | `GPIO2` / `GPIO1` | 低电平有效充电状态 + ADC 电池电压采样 |

### Flash 分区表（`16 MB`）

| 分区名 | Type / Subtype | 偏移地址 | 大小 | 用途 |
| :--- | :--- | :--- | :--- | :--- |
| `nvs` | `data` / `nvs` | `0x009000` | 24 KB | 系统设置与网络缓存 |
| `phy_init` | `data` / `phy` | `0x00F000` | 4 KB | RF 射频校准 |
| `otadata` | `data` / `ota` | `0x010000` | 8 KB | OTA 活动槽位状态 |
| `ota_0` | `app` / `ota_0` | `0x020000` | 5.0 MB | 固件槽 A |
| `ota_1` | `app` / `ota_1` | `0x520000` | 5.0 MB | 固件槽 B |
| `assets` | `data` / `spiffs` | `0xA20000` | 5.875 MB | 持久化 `.n4p` 桌面插件存储（`/storage`） |

---

## 按键交互说明

| 当前页面 | 按键操作 | 功能 |
| :--- | :--- | :--- |
| **桌面 1** | 短按 `UP` | 进入永久保留的**负一屏**（系统监控 / 实时文本流） |
| **负一屏** | 短按 `DOWN` | 返回桌面 1 |
| **桌面页面** | 短按 `UP` / `DOWN` | 切换已安装的 `.n4p` 桌面槽位 |
| **桌面页面** | 短按 `OK` | 进入**设置**菜单 |
| **设置页面** | 短按 `UP` / `DOWN` | 移动光标 / 调整参数 |
| **设置页面** | 短按 `OK` | 进入子菜单 / 切换开关 / 确认操作 |
| **设置页面** | **长按 `UP`（1.0 秒）** | 返回上一级菜单（在根菜单时退出设置） |

---

## 快速开始

### 环境要求

- [ESP-IDF v5.5](https://docs.espressif.com/projects/esp-idf/zh_CN/v5.5/esp32s3/get-started/)（含 `xtensa-esp32s3` 工具链）
- Python 3.10+ 及 `Pillow`（可选，仅在打包自定义 PNG 图标或重新生成位图字库时需要）

### 编译与烧录

```bash
# 1. 激活 ESP-IDF v5.5 环境
. $IDF_PATH/export.sh
# （若使用项目 ./tools/ 下的本地工具链，可执行：source env.sh）

# 2. 编译固件
cd firmware
idf.py set-target esp32s3
idf.py build

# 3. 烧录并查看串口日志（请将 <PORT> 替换为实际串口，如 /dev/cu.usbmodemXXXX 或 /dev/ttyACM0）
idf.py -p <PORT> flash monitor
```

> **提示**：首次刷写自定义固件前，建议先使用 `esptool` 备份设备整片原厂 Flash 镜像。

---

## 桌面插件开发（`.n4p`）

新建目录并编写 `manifest.json`（可选拆分为 `layout.json`、`data_sources.json` 与 `assets/*.png`），使用打包工具生成单个 `.n4p` 文件：

```bash
# 将插件目录打包为单个 .n4p 文件
python3 plugins/tools/pack_plugin.py plugins/desktop1_weather -o plugins/dist/desktop1_weather.n4p

# 校验包头魔数、API 版本、CRC32 与 JSON 合法性
python3 plugins/tools/pack_plugin.py --verify plugins/dist/desktop1_weather.n4p
```

完整绘制指令、模板变量、`http_json` 接口提取与事务回退说明请参见 [plugins/README.md](./plugins/README.md)。

---

## 路线图

- [x] ESP32-S3 基础固件骨架（`SSD2683` 墨水屏、`PCF8563` RTC、`ES8311` 音频、按键管理）
- [x] 风格 3 高清状态栏与完整设备端设置菜单
- [x] 统一网络同步与弱网三次重试（SNTP 校时 + 天气 + 在线谨言）
- [x] 永久负一屏（系统资源监控 + UTF-8 实时文本流视图）
- [x] 单文件 `.n4p` 桌面插件运行时与事务回退管理器
- [x] Rust 配套 CLI 子项目（通过 BLE / Wi-Fi / USB 推送新增/替换 `.n4p` 插件、实时日志与 WebSocket/HTTP 文本流推送、设备诊断与固件备份）
- [ ] 更多社区桌面插件（番茄钟、GitHub/CI 状态看板、日程待办）
- [ ] OTA 无线固件升级

---

## 参与贡献

欢迎提交 Issue、桌面插件与 Pull Request！提交新插件前请先执行 `pack_plugin.py --verify` 校验包结构，并尽量附上 `400×300` 渲染预览图。
