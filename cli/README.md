# code-buddy CLI

面向 **code-buddy（Zectrix Note 4 / ESP32-S3 墨水屏桌面搭子）** 的 Rust 配套命令行工具。
参考 `gh` / `kubectl` / `docker` 等主流 CLI 的交互风格，支持 **蓝牙 BLE、Wi-Fi、USB** 三种连接方式，一次 `connect` 保存默认设备，后续所有命令开箱即用。

---

## 核心功能

- **多通道连接（BLE / Wi-Fi / USB）**
  - `code-buddy scan` 自动发现 USB（`VID 0x303A / PID 0x1001`）、Wi-Fi（mDNS `_codebuddy._tcp.local.`）与蓝牙 BLE 设备
  - `code-buddy connect <usb|wifi|ble>` 一键连接并持久化默认配置（`~/.config/code-buddy/config.toml`），任意命令均可用 `-t/--transport` 临时覆盖
  - **BLE 持久会话保活**：通过 BLE 连接后自动在后台保持活跃 GATT 连接，后续所有命令复用同一条链路免重连；执行 `code-buddy disconnect` 立即断开，或连续 **3 分钟（180s）无交互**时自动断开省电（可通过 `CODE_BUDDY_BLE_IDLE_SECS` 调整）
- **设备控制与配置（`status` / `reboot` / `shutdown` / `wifi` / `location` / `weather` / `refresh`）**
  - `code-buddy status` 查看当前 CLI 连接链路状态、真实 RPC 延迟、BLE 持久会话剩余倒计时、设备 Wi-Fi/BLE 状态与电量（支持 `--watch` / `--json`）
  - `code-buddy reboot` / `code-buddy shutdown` 远程重启或关机（关机默认二次确认，支持 `-y`）
  - `code-buddy wifi set/status/scan/clear` 直接在 CLI 为设备配置 Wi-Fi 联网、扫描热点或切换省电/常连/离线模式
  - `code-buddy location set/get/search` 配置天气地址与经纬度（内置国内/全球常用城市离线坐标库 + Open-Meteo 地理编码自动解析）
  - `code-buddy weather set/status/clear` 配置和风天气 JWT 认证凭据（API Host / 开发者 ID / 项目 ID / 凭据 ID / Ed25519 私钥）
  - `code-buddy refresh`（别名 `sync`）立即触发设备联网同步时间、天气、谨言与桌面插件数据
- **完整硬件与资源状态查询（`info`）**
  - 输出芯片规格、**全部 MAC 地址**（Wi-Fi STA / Wi-Fi AP / BLE / Base eFuse MAC）、Flash/PSRAM/屏幕/RTC/音频/NFC 状态
  - 以进度条可视化展示实时 **CPU、内部 SRAM、PSRAM、Flash、SPIFFS 与电池电量/电压/充电状态**，支持 `--watch` 实时监控与 `--json` 输出
- **固件包备份（`backup`）**
  - 支持备份运行固件（`running`）、完整 16MB SPI Flash（`full`）、SPIFFS 插件区（`assets`）及 `ota0`/`ota1`/`nvs`
  - 自动校验并生成 `.sha256` 校验文件；USB 完整备份支持自动调用 `esptool`
- **桌面插件导入与替换（`desktop`）**
  - 支持直接导入 `.n4p` 文件或插件源码目录（自动本地校验 `N4P1` 魔数、API 版本、IEEE CRC32、JSON 与图标边界）
  - **严格禁止跳号**：可指定已存在位置替换（如 `--slot 2`）或顺序追加下一位，如当前仅存在桌面 1、2 时自动拒绝 `--slot 5`
- **实时固件日志查看（`logs`）**
  - 类似 `tail -f` 实时查看固件输出日志，支持 `--level`、`--tag`、`--grep`、`--timestamps`、`--raw` 与断线自动重连
- **多源实时推流到负一屏（`stream`）**
  - **日志流**：跟踪本地日志文件（`tail -f`）、读取管道 `stdin` 或直接 `--exec` 运行命令推送输出
  - **HTTP 流**：支持 SSE (`text/event-stream`) / 分块流与定时轮询 REST API（支持 `--json-path` 字段提取）
  - **WebSocket 流**：连接 `ws://` / `wss://` 实时转发文本帧（支持初始订阅消息、断线重连与 `--json-path`）
  - 自动清理 ANSI 颜色转义序列并校验可打印 UTF-8，确保墨水屏清晰显示
- **多 Agent 任务看板接入与推送（`agent`）**
  - `code-buddy agent init` 一键无损初始化、检查或卸载 **Codex (Desktop / CLI)**、**ZCode CLI**、**Antigravity (AGY)**、**Claude Desktop / Code** 与 **DeepSeek Desktop (`dsh`)** 的 Hooks / 观测插件配置（自动备份原配置为 `.code-buddy.bak`）
  - `code-buddy agent serve`（别名 `agent hub`）按需启动本机轻量 HTTP/WebSocket 状态聚合服务，通过 **Wi-Fi / BLE / USB** 实时推送多 Agent 任务状态（待审批 / 待确认 / 异常中断 / 执行中 / 已完成）到设备桌面 2
- **帮助与版本**
  - `code-buddy --help` / `code-buddy help <子命令>`、`code-buddy version` / `code-buddy --version`

---

## 构建与安装

```bash
cd cli
cargo build --release

# 安装到 ~/.cargo/bin（可选）
cargo install --path .
```

> 若系统 `rustup` 未设置默认工具链，可先执行 `rustup default stable` 或使用 `cargo +<toolchain> build --release`。

---

## 常用命令速查

### 1. 扫描与连接设备

```bash
# 扫描所有通道（USB + Wi-Fi mDNS + BLE）
code-buddy scan
code-buddy scan --ble --duration 5

# 连接并设为默认设备
code-buddy connect usb                       # 自动识别 ESP32-S3 USB 串口
code-buddy connect usb /dev/cu.usbmodem1101  # 手动指定串口
code-buddy connect wifi 192.168.1.42         # Wi-Fi 连接（默认端口 8080）
code-buddy connect ble                       # 自动连接扫描到的首个 BLE 设备
code-buddy connect ble code-buddy            # 按名称或地址指定 BLE 设备

# 查看连接状态 / 断开
code-buddy status
code-buddy status --watch
code-buddy disconnect
```

### 2. 设备电源、Wi-Fi 配网、天气地点与立即刷新

```bash
# 重启 / 关机（关机支持 -y 跳过交互确认）
code-buddy reboot
code-buddy shutdown
code-buddy shutdown -y

# 为设备配置 Wi-Fi 并立即联网（支持设置模式与同步间隔）
code-buddy wifi set MyWiFi MyPassword --mode always-on --interval 30
code-buddy wifi status
code-buddy wifi scan
code-buddy wifi clear

# 配置天气地址（自动解析经纬度，或手动指定 --lat / --lon）
code-buddy location set 广州越秀
code-buddy location set 深圳南山 --lat 22.5333 --lon 113.9304
code-buddy location get
code-buddy location search 杭州

# 立即触发设备网络刷新（校时 + 天气 + 谨言 + 插件数据源）
code-buddy refresh
code-buddy refresh --target weather
```

### 3. 查看固件与硬件信息

```bash
code-buddy info            # 查看全部硬件(含 MAC) + 资源与电池状态
code-buddy info --watch    # 每 3 秒动态刷新
code-buddy info --json     # JSON 格式输出
```

### 4. 备份固件包

```bash
# 备份当前运行的固件镜像（自动生成 .sha256 文件）
code-buddy backup

# 通过 USB 备份完整 16MB Flash 到指定路径
code-buddy backup --scope full -o ./backup/note4_16mb.bin

# 仅备份 SPIFFS 桌面插件区
code-buddy backup --scope assets -o ./backup/assets.bin
```

### 5. 导入与管理桌面插件

```bash
# 离线校验本地 .n4p 插件包或插件源码目录
code-buddy desktop inspect ../plugins/dist/desktop1_weather.n4p

# 查看设备当前全部桌面槽位
code-buddy desktop list

# 顺序导入新桌面（若当前有桌面 1、2，自动追加为桌面 3）
code-buddy desktop import ../plugins/dist/my_desk.n4p

# 指定替换已存在的桌面 2（固件事务替换，失败自动回退）
code-buddy desktop import ../plugins/dist/my_desk.n4p --slot 2

# 跳号将被严格拒绝（例如仅存在桌面 1、2 时执行 --slot 5 会直接报错拦截）
code-buddy desktop import ../plugins/dist/my_desk.n4p --slot 5

# 删除桌面 2
code-buddy desktop remove 2
```

### 6. 类似 `tail -f` 查看固件日志

```bash
code-buddy logs                          # 默认 tail -f 实时跟踪
code-buddy logs -f --level W             # 仅查看 WARN 及以上级别
code-buddy logs -f --tag note4_app       # 按 Tag 过滤
code-buddy logs -f --grep "Wi-Fi|sync"   # 正则过滤 + 本机时间戳
code-buddy logs --no-follow -n 100       # 拉取最近 100 行后退出
```

### 7. 推流到固件负一屏（日志 / HTTP / WebSocket）

```bash
# 推送本地日志文件（tail -f）
code-buddy stream log /var/log/app.log --label "APP LOG"

# 通过管道推送任意命令输出
kubectl logs -f deploy/api | code-buddy stream log --label "K8S API"

# 直接执行命令并实时推流
code-buddy stream log --exec "cargo test -- --nocapture" --label "CARGO"

# 推送 HTTP SSE 实时流
code-buddy stream http https://example.com/events --mode stream --label "SSE"

# 定时轮询 HTTP JSON 接口并提取指定字段
code-buddy stream http https://api.example.com/ticker \
  --mode poll --interval 5 --json-path data.price --label "TICKER"

# 推送 WebSocket 实时流
code-buddy stream ws wss://stream.example.com/ws \
  --send '{"op":"subscribe","channel":"alerts"}' \
  --json-path payload.msg --label "ALERTS"

# 一次性发送文本 / 清空负一屏恢复硬件监控页
code-buddy stream text "Build #42 succeeded!"
code-buddy stream clear
```

### 8. 多 Agent 任务看板（桌面 2：`agent`）

将本机运行的 **Codex (Desktop / CLI)**、**ZCode CLI**、**Antigravity (AGY)**、**Claude Desktop / Code** 与 **DeepSeek Desktop (`dsh`)** 的任务状态实时聚合推送到 Note 4 桌面 2（支持 **Wi-Fi / BLE / USB** 全部通道；BLE 下依托持久会话代理，运行 `agent serve` 期间仍可并发执行 `status`、`logs` 等命令）：

```bash
# 1. 一键初始化全部支持的 Agent Hooks / 插件（无损合并并自动生成 .code-buddy.bak 备份）
code-buddy agent init --all

# 也可按需单独初始化（支持 --codex / --zcode / --agy / --claude / --dsh）、查看状态或卸载
code-buddy agent init --claude --dsh
code-buddy agent init --status
code-buddy agent init --remove --all

# 自定义本地 Hub 地址/端口或 CLI 路径（默认 127.0.0.1:17890）
code-buddy agent init --all --hub-host 127.0.0.1 --hub-port 17890

# 2. 启动本机聚合服务并实时推送到桌面 2（默认监听 127.0.0.1:17890，每 45s 心跳校准）
code-buddy agent serve

# 预置 10 条示例任务（3 页），快速验证设备端翻页与状态样式
code-buddy agent serve --demo

# 常用可选参数：自定义端口、心跳、已完成保留时长、目标槽位或纯本地调试模式
code-buddy agent serve --hub-port 17890 --heartbeat 45 --done-ttl 180
code-buddy agent serve --slot 2 --plugin-id desktop2_agent
code-buddy agent serve --no-device
```

本地聚合服务运行期间同时暴露轻量调试接口：
- `GET http://127.0.0.1:17890/status` — 查看当前聚合的任务快照 JSON
- `POST http://127.0.0.1:17890/clear`（追加 `?all=1` 清空全部）— 清理已完成任务
- `ws://127.0.0.1:17890/ws` — 实时订阅状态变更广播

### 9. 帮助与版本

```bash
code-buddy --help
code-buddy help agent
code-buddy help desktop
code-buddy version
```

---

## 通信协议说明

详细的 USB / Wi-Fi / BLE 协议与 GATT UUID 定义请参阅 [PROTOCOL.md](./PROTOCOL.md)。
