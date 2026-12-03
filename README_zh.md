<div align="center">

# code-buddy

**开源、插件化驱动的 ESP32-S3 墨水屏桌面搭子固件与生态**

[![ESP-IDF](https://img.shields.io/badge/ESP--IDF-v5.5-E7352C?logo=espressif&logoColor=white)](https://docs.espressif.com/projects/esp-idf/en/v5.5/)
[![Target](https://img.shields.io/badge/Target-ESP32--S3-007ACC)](https://www.espressif.com/en/products/socs/esp32-s3)
[![Display](https://img.shields.io/badge/Display-4.2%22%20400%C3%97300%20E--Paper-222222)](#硬件规格)
[![Plugin Format](https://img.shields.io/badge/Plugins-.n4p%20%E5%8D%95%E6%96%87%E4%BB%B6%E6%8F%92%E4%BB%B6-2EA44F)](./plugins/README.md)
[![Changelog](https://img.shields.io/badge/Changelog-Keep%20a%20Changelog-E05735)](./CHANGELOG_zh.md)

[English](./README.md) | **简体中文**

</div>

---

**code-buddy** 是一套面向 **Zectrix Note 4**（`ESP32-S3` + 4.2 英寸 `400×300` 黑白 `SSD2683` 墨水屏）打造的低功耗开源固件与桌面插件平台。它将桌面墨水屏设备变成可自由定制的开发者桌面伴侣，支持单文件热插拔桌面插件（`.n4p`）、永久保留的负一屏（系统监控 / 实时文本流终端）、弱网自动重试同步与整点语音播报。

> **已内置 Rust 配套 CLI**：详见 [`cli/`](./cli/README.md)，支持蓝牙 BLE、Wi-Fi（mDNS + HTTP/WebSocket）与 USB 串口三通道连接，可向负一屏推流、运行**桌面 2 多 Agent 状态聚合服务（Hooks Hub）**、管理 `.n4p` 桌面插件、远程配网/定位及备份固件。

---

## 桌面功能与示例截图

code-buddy 将所有桌面页面解耦为可热插拔的单文件 `.n4p` 插件。目前已提供两套核心桌面，分别覆盖日常桌面信息看板与多 AI Agent 任务实时监控：

### 桌面 1：天气时钟看板（`desktop1_weather.n4p`）

出厂内置默认桌面（仅 ~3.5 KB），专注高清晰日常信息展示与**多日超低功耗待机**：

- **大字时钟与农历**：62px 像素对齐时钟（支持 12/24 小时制）、公历日期、星期及 1900–2099 农历显示（可在设置页开关），底层由 `PCF8563` 硬件 RTC 走时并支持 SNTP / HTTPS 自动校时。
- **实时天气、空气质量与三日预报**：接入 Open-Meteo 展示当前温度、湿度、WMO 天气图标、反白 AQI 等级徽标（`优`/`良` 等）以及未来三天天气预报，同时持久化至 NVS 离线缓存。
- **今日谨言与整点语音播报**：每日联网刷新古诗词/名句（一言 / 今日诗词），支持可选的中文整点语音播报（按需拉起 `ES8311` 并在播报完成后立即彻底释放 I2S 与功放）。
- **多日低功耗待机**：结合 ESP32-S3 动态调频（`160→40 MHz`）、FreeRTOS Tickless 自动浅睡（插上 USB 时自动锁定不断连）、BLE Modem Sleep（`+3 dBm` 发射功率）、Wi-Fi 按需联网（同步后即刻 `esp_wifi_stop`）与帧缓冲像素差异比对跳过冗余刷新。

<p align="center">
  <img src="./docs/images/desktop1_weather.png" alt="桌面 1 - 天气时钟看板示例（Zectrix Note 4）" width="600" />
</p>

### 桌面 2：多 Agent 任务监控看板（`desktop2_agent.n4p`）

专为 AI 编程开发者打造的实时任务看板，让桌面墨水屏变身常驻可见的 **Agent 执行态势中控台**：

- **多 Agent 统一接入与实时监控**：同时监控本机并发运行的 **Codex（Desktop / CLI）**、**Antigravity（AGY）**、**ZCode CLI**、**Claude Desktop / Code** 与 **DeepSeek Desktop（`dsh`）** 任务状态。通过 `code-buddy agent init --all` 无损注入 Hooks / Cordis 观测插件（自动备份原配置），由本地轻量聚合服务 `code-buddy agent serve` 汇总状态并通过 **Wi-Fi / BLE / USB** 实时推送到设备桌面。
- **纯 1bpp 高对比度分级预警**：紧急项自动置顶，确保 Agent 需要人工介入时一眼捕捉：
  - **待审批（`Approval`）**：左侧 4px 实心告警竖条 + 反白锁形胶囊 + 顶部 `! 需处理 N` 汇总徽标，即时提醒命令行执行 / Git Push 等权限审批请求。
  - **待确认（`Confirm`）**：左侧 4px 实心告警竖条 + 反白 `? 待确认` 胶囊，精准捕获 LLM 提问等待确认的场景（且不覆盖宿主工具原有权限弹窗）。
  - **异常中断（`Error`）**：左侧虚线告警竖条 + 反白 `× 异常中断` 胶囊，第一时间呈现工具失败、任务取消或上游网络错误。
  - **执行中（`Running`）**：清晰描边 `▶ 执行中` 胶囊展示当前执行步骤详情，并由设备端本地每 **15 秒** 自动走表刷新耗时（`1h2m3s` / `3m10s` / `42s`），无需主机高频轮询。
  - **已完成（`Done`）**：反白实底 `✓ 已完成` 胶囊；任务总数超过 12 条时自动清理已完成项并前移补位，也可在设备端随时**双击 `OK`** 一键清空已完成任务并回传同步本地 Hub。
- **多页翻页与智能截断**：每页展示 4 条任务（最多支持 16 条 / 4 页），在桌面内**短按 `UP` / `DOWN`** 即可流畅上下翻页（`1/3`）；固件按 UTF-8 实际像素宽度自动截断超长标题/详情并追加 `...`，杜绝与右侧状态胶囊或耗时重叠。
- **面向长时间持续运行加固**：HTTP/JSON 与 mbedTLS 均走 8 MB PSRAM 避免内部 SRAM 碎片耗尽、`always_on` Wi-Fi 断线自动指数退避重连、高频 Hook 推送 800ms 合并防刷屏风暴、空闲心跳帧缓冲完全一致时自动跳过墨水屏硬件刷新。

<p align="center">
  <img src="./docs/images/desktop2_agent.png" alt="桌面 2 - 多 Agent 任务看板（分级预警与分页示例）" width="600" />
  <br />
  <em>多 Agent 并发任务监控：待审批 / 待确认 / 异常中断分级预警、执行中走表与 3 页分页（Codex · Antigravity · ZCode）</em>
</p>

<p align="center">
  <img src="./docs/images/desktop2_agent_running.png" alt="桌面 2 - 多 Agent 任务看板（全部执行中示例）" width="600" />
  <br />
  <em>多 Agent 并发执行状态视图：底部实时统计各 Agent 任务数并自动走表监控</em>
</p>

**桌面 2（Agent 任务看板）快速启用：**

```bash
# 1. 一键初始化 Codex / Antigravity / ZCode / Claude / DSH Hooks（无损合并并自动生成 .bak 备份）
code-buddy agent init --all

# 2. 启动本地 Agent 聚合服务并实时推送到 Note 4（追加 --demo 可预置 10 条示例任务体验翻页）
code-buddy agent serve
```

---

## 核心特性

- **与固件低耦合的单文件桌面插件（`.n4p`）**
  - 所有桌面页面与基础固件彻底解耦：既可用单个 `manifest.json` 编写，也可按多文件（`manifest.json` + `layout.json` + `data_sources.json` + `assets/*.png`）组织，再通过 `plugins/tools/pack_plugin.py` 打包为单个 `.n4p` 文件。
  - 默认提供**桌面 1（`desktop1_weather.n4p`，仅 ~3.5 KB）**与**桌面 2（`desktop2_agent.n4p`，多 Agent 任务看板）**。
  - 同时支持主动拉取型 `http_json` 数据源与 CLI 实时推送型 `desktop.push_data`（带分页列表与本地计时器），**无需重新编译固件**。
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
├── VERSION                                # 固件与 CLI 统一版本号（唯一数据源）
├── CHANGELOG.md                           # 版本变更日志（英文，遵循 Keep a Changelog 1.1.0）
├── CHANGELOG_zh.md                        # 版本变更日志（简体中文）
├── README.md                              # 项目说明文档（英文）
├── README_zh.md                           # 项目说明文档（简体中文）
├── scripts/                               # 版本发布与日志提取脚本（`release.py`, `extract_changelog.py`）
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
│   ├── desktop2_agent/                    # 桌面 2 多 Agent 任务看板源码与 1bpp 图标
│   ├── dist/                              # 打包产物（单文件 .n4p 插件：桌面 1 & 桌面 2）
│   └── tools/pack_plugin.py               # 多文件 -> 单文件 .n4p 打包与校验工具
├── docs/images/                           # 设备与桌面示例截图
└── prototype/
    ├── desktop1.html                      # 400×300 桌面 1 交互式 HTML 原型
    └── desktop2_agent.html                # 400×300 桌面 2 Agent 任务看板交互式原型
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
| **全局任意页** | **同时长按 `UP + DOWN`（3.0 秒）** | 安全关机（清空墨水屏并切断电池供电自锁） |
| **桌面页面** | **长按 `OK`（1.5 秒）** | 进入设备端**设置**菜单 |
| **桌面 1** | **长按 `UP`（1.5 秒）** | 进入永久保留的**负一屏**（系统监控 / 实时文本流） |
| **负一屏** | **长按 `DOWN`（1.5 秒）** | 返回桌面 1 |
| **负一屏** | 短按 `OK` | 清空当前 CLI 文本流并返回系统监控视图 |
| **桌面页面** | **长按 `UP` / `DOWN`（1.5 秒）** | 切换已安装的 `.n4p` 桌面槽位 |
| **桌面页面** | 短按 `UP` / `DOWN` | 桌面内翻页 / 选择（如在桌面 2 上下翻页 `1/3`） |
| **桌面页面** | 短按 `OK` | 手动触发一次网络同步并全刷 |
| **桌面页面** | **双击 `OK`** | 桌面内快捷操作（如在桌面 2 一键清理已完成 Agent 任务并同步 Hub） |
| **设置页面** | 短按 `UP` / `DOWN` | 移动光标 / 调整参数 |
| **设置页面** | 短按 `OK` | 进入子菜单 / 切换开关 / 确认操作 |
| **设置页面** | **长按 `UP` 或 `OK`（1.5 秒）** | 返回上一级菜单（在根菜单时退出设置） |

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
- [x] 桌面 2 多 Agent 任务监控看板（`desktop2_agent.n4p`）与 Codex / Antigravity / ZCode / Claude / DSH 聚合服务
- [x] 多日待机低功耗与长稳运行加固（Tickless 自动浅睡、BLE Modem Sleep、mbedTLS PSRAM 卸载、帧缓冲比对跳过无效刷新、Wi-Fi 自动退避重连）
- [ ] 更多社区桌面插件（番茄钟、GitHub/CI 状态看板、日程待办）
- [ ] OTA 无线固件升级

---

## 版本管理与发布

- **版本号唯一数据源**：全项目版本号统一维护在根目录 [`VERSION`](./VERSION)（遵循语义化版本 `MAJOR.MINOR.PATCH`）。ESP-IDF 固件构建（`firmware/CMakeLists.txt` -> `note4_version.h`）与 Rust CLI 构建（`cli/build.rs` -> `CB_APP_VERSION`）都会在编译时自动读取。
- **版本变更日志**：所有功能新增、变更与修复统一记录在 [`CHANGELOG_zh.md`](./CHANGELOG_zh.md) / [`CHANGELOG.md`](./CHANGELOG.md)（遵循 [Keep a Changelog](https://keepachangelog.com/zh-CN/1.1.0/)）。
- **标准发版流程**：
  ```bash
  # 1. 一键升级 VERSION、同步 cli/Cargo.toml 与 Cargo.lock，并在 CHANGELOG_zh.md / CHANGELOG.md 顶部生成新版本草稿
  python3 scripts/release.py bump 0.5.2

  # 2. 检查 CHANGELOG.md / CHANGELOG_zh.md 与变更内容并提交
  git commit -am "chore(release): prepare v0.5.2"

  # 3. 自动校验并创建带完整中英双语更新说明的附注标签（Annotated Tag）
  python3 scripts/release.py tag

  # 4. 推送代码与标签（GitHub Actions 将自动构建固件/CLI，并提取中英双语更新说明发布 GitHub Release）
  git push origin main && git push origin v0.5.2
  ```

---

## 参与贡献

欢迎提交 Issue、桌面插件与 Pull Request！提交新插件前请先执行 `pack_plugin.py --verify` 校验包结构，并尽量附上 `400×300` 渲染预览图。
