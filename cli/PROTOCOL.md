# code-buddy CLI ↔ Firmware Wire Protocol (`v1.0`)

本文档定义 `code-buddy` Rust CLI 与 Zectrix Note 4 (`ESP32-S3`) 固件之间跨 **USB / Wi-Fi / Bluetooth BLE** 三种传输层的统一通信协议。所有命令语义与固件内 `Note4PluginManager`、`Note4TextStream`、`Note4SysMetricsSampler` 保持 1:1 映射。

---

## 1. 传输层映射

### 1.1 USB-Serial/JTAG (`VID 0x303A`, `PID 0x1001`, 115200 baud)
- **日志复用**：原始 ESP-IDF 日志（如 `I (1234) note4_app: ...`）直接输出到串口，供 `code-buddy logs -f` 实时解析与展示。
- **JSON-RPC 帧**：以固定前缀 `@CB1:` 开头、`\n` 结尾的单行 JSON，CLI 自动将 RPC 响应帧与普通固件日志分离：
  - 请求：`@CB1:{"id":1,"method":"system.info","params":{}}\n`
  - 响应：`@CB1:{"id":1,"ok":true,"result":{...}}\n`
  - 错误：`@CB1:{"id":1,"ok":false,"error":{"code":"ERR_CODE","message":"..."}}\n`
- **整片 16MB Flash 备份**：`code-buddy backup --scope full`（或 `--mode esptool`）直接调用 `esptool` 读取 `0x000000..0x1000000`；运行态分区备份可使用 `firmware.backup.*` RPC。

### 1.2 Wi-Fi HTTP REST + WebSocket (默认端口 `8080`)
- **mDNS 零配置发现**：服务类型 `_codebuddy._tcp.local.`，TXT 记录建议包含 `fw=<version>`、`mac=<wifi_sta_mac>`、`board=note4`。
- **可选认证**：`Authorization: Bearer <token>`。
- **接口表**：

| 方法 | 路径 | 说明 |
|---|---|---|
| `POST` | `/api/v1/session` | 设置 CLI 连接状态 `{"connected": true/false}`（驱动顶部 `>_` 徽标） |
| `GET` | `/api/v1/info` | 返回完整 `DeviceInfo` JSON（固件、全部硬件含 MAC、资源含电池、网络、桌面） |
| `GET` | `/api/v1/desktops` | 返回 `{"slots": [DesktopSlotInfo, ...]}`（1-based 连续编号） |
| `POST` | `/api/v1/desktops?slot=<1..8>&mode=<replace\|append>` | 上传原始 `.n4p` 二进制（`application/octet-stream`，附带 `X-Plugin-Crc32`） |
| `DELETE` | `/api/v1/desktops/<slot>` | 删除指定桌面（禁止删除最后一个桌面） |
| `GET` | `/api/v1/firmware/backup?scope=<running\|assets\|ota0\|ota1\|nvs\|full>` | 流式下载固件二进制（附带 `Content-Length` 与可选 `X-Firmware-Sha256`） |
| `WS` | `/api/v1/logs/ws?tail=<N>` | WebSocket 实时推送固件日志（`tail -f`） |
| `POST` | `/api/v1/stream/text` | 向负一屏推送 UTF-8 文本 `{"source": "...", "text": "..."}` |
| `DELETE` | `/api/v1/stream/text` | 清空负一屏文本流，恢复硬件资源监控页 |
| `POST` | `/api/v1/power/reboot` | 重启设备 `{"delay_ms": 200}` -> `PowerAck` |
| `POST` | `/api/v1/power/shutdown` | 关闭设备（清屏并切断电池自锁） `{"delay_ms": 200}` -> `PowerAck` |
| `POST` | `/api/v1/wifi/config` | 写入 Wi-Fi 配置到 NVS 并按需立即联网 -> `WifiConfigStatus` |
| `GET` | `/api/v1/wifi/config` | 查询已保存的 Wi-Fi 配置与实时联网状态 -> `WifiConfigStatus` |
| `GET` | `/api/v1/wifi/scan` | 请求设备扫描周围 2.4GHz 热点 -> `{"aps": [WifiApInfo, ...]}` |
| `DELETE` | `/api/v1/wifi/config` | 清除已保存的 Wi-Fi 凭据并断开连接 |
| `POST` | `/api/v1/location` | 写入天气地点与经纬度（`Note4Config`）并按需立即刷新 -> `LocationConfig` |
| `GET` | `/api/v1/location` | 查询当前配置的天气地点与经纬度 -> `LocationConfig` |
| `POST` | `/api/v1/network/refresh` | 立即触发网络刷新 `{"target": "all"\|"time"\|"weather"\|"plugins", "render": true}` -> `RefreshResult` |

### 1.3 Bluetooth Low Energy (BLE GATT)
- **自定义 128-bit UUID 命名空间**：`c0de000X-b0dd-4e04-a530-4e4f54453400`
  - Service: `c0de0001-b0dd-4e04-a530-4e4f54453400`
  - `RPC_RX` (Write With Response): `c0de0002-b0dd-4e04-a530-4e4f54453400`
  - `RPC_TX` (Notify): `c0de0003-b0dd-4e04-a530-4e4f54453400`
  - `LOG_TX` (Notify，实时日志流): `c0de0004-b0dd-4e04-a530-4e4f54453400`
  - `STREAM_RX` (Write Without Response，负一屏高频推流): `c0de0005-b0dd-4e04-a530-4e4f54453400`
- **BLE 分包帧格式**（适应 GATT MTU，每帧 5 字节头）：
  `[flags: u8][seq: u16 LE][len: u16 LE][payload bytes...]`
  - `flags & 0x01`: 起始帧 (`BLE_FRAME_START`)
  - `flags & 0x02`: 结束帧 (`BLE_FRAME_END`)
  - 重组后与 USB 共享完全相同的 JSON-RPC 请求/响应结构。

---

## 2. 统一 RPC 方法清单（USB / BLE）

| Method | Params | Result |
|---|---|---|
| `session.set` | `{"connected": bool}` | `{"ok": true}` |
| `system.info` | `{}` | `DeviceInfo` |
| `desktop.list` | `{}` | `{"slots": [DesktopSlotInfo, ...]}` |
| `desktop.upload.begin` | `{"slot": 1..8, "mode": "replace"\|"append", "size": usize, "crc32": u32}` | `{"transfer_id": "...", "chunk_size": 1024}` |
| `desktop.upload.chunk` | `{"transfer_id": "...", "offset": usize, "data_b64": "..."}` | `{"received": usize}` |
| `desktop.upload.commit` | `{"transfer_id": "...", "slot": 1..8, "mode": "...", "crc32": u32}` | `DesktopImportResult` |
| `desktop.remove` | `{"slot": 1..8}` | `{"ok": true}` |
| `firmware.backup.begin` | `{"scope": "running"\|"assets"\|...}` | `{"scope": "...", "total_bytes": u64, "chunk_size": usize, "sha256": "..."}` |
| `firmware.backup.chunk` | `{"scope": "...", "offset": u64, "length": u64}` | `{"offset": u64, "data_b64": "..."}` |
| `logs.subscribe` | `{"enabled": bool, "tail": usize}` | `{"ok": true}` |
| `stream.push` | `{"source": "...", "text": "..."}` | `{"ok": true}` |
| `stream.clear` | `{}` | `{"ok": true}` |
| `power.reboot` | `{"delay_ms": u32}` | `{"accepted": true, "action": "reboot", "delay_ms": u32}` |
| `power.shutdown` | `{"delay_ms": u32}` | `{"accepted": true, "action": "shutdown", "delay_ms": u32}` |
| `wifi.config.set` | `WifiConfigRequest` (`ssid`, `password`, `mode?`, `refresh_interval_min?`, `standby_network?`, `connect_now`) | `WifiConfigStatus` |
| `wifi.config.get` | `{}` | `WifiConfigStatus` |
| `wifi.scan` | `{}` | `{"aps": [WifiApInfo, ...]}` |
| `wifi.config.clear` | `{}` | `{"ok": true}` |
| `location.set` | `{"name": "...", "latitude": f64, "longitude": f64, "refresh_now": bool}` | `LocationConfig` |
| `location.get` | `{}` | `LocationConfig` |
| `network.refresh` | `{"target": "all"\|"time"\|"weather"\|"plugins", "render": bool}` | `RefreshResult` |

---

## 3. 桌面槽位编号与禁止跳号规则

- 用户侧桌面编号从 **`1`** 开始，最多 **`8`** 个（对应固件内部 `slot_0.n4p` .. `slot_7.n4p`）。
- 槽位 `0`（负一屏）为系统永久保留页面，禁止覆盖。
- 若当前设备已有 `N` 个桌面（`1..=N`）：
  - 未指定 `--slot`：顺序新增为桌面 `N + 1`（`N < 8`）。
  - `--slot S` 满足 `1 <= S <= N`：事务替换已有桌面 `S`（支持自动回滚）。
  - `--slot S` 满足 `S == N + 1`：顺序新增为桌面 `N + 1`。
  - `--slot S` 满足 `S > N + 1`：**严格拒绝（禁止跳号）**。例如当前仅有桌面 1 和桌面 2 时，不允许推送到桌面 5。

---

## 4. 固件侧实现清单（Firmware Status）

> `firmware/components/note4_cli` 已完整挂载对外三路传输层与全部业务/控制指令，与 `Note4PluginManager`、`Note4TextStream`、`Note4SysMetricsSampler`、`Note4ConfigStore`、`Note4WifiManager`、`Note4SyncManager` 及 `Shutdown()`/`esp_restart()` 对接完毕。

### A. 前序基础 CLI 能力（已实现）
- [x] **USB `@CB1:` 串口 RPC 解析器**：监听 USB-Serial/JTAG RX 行，解析 `@CB1:{...}\n` 并回包（与 ESP-IDF 日志复用）
- [x] **Wi-Fi HTTP + WebSocket 服务端**：启用 `CONFIG_HTTPD_WS_SUPPORT=y`、注册 `/api/v1/*` 路由，并广播 mDNS `_codebuddy._tcp.local.`
- [x] **Bluetooth BLE GATT 服务端**：启用 NimBLE (`CONFIG_BT_ENABLED=y` / `CONFIG_BT_NIMBLE_ENABLED=y`)，注册 `c0de0001..0005` 服务与特征值并实现 5 字节头分包重组
- [x] **基础指令处理**：
  - [x] `session.set` / `POST /api/v1/session`（调用 `Note4GetTextStream().SetCliConnected(...)`）
  - [x] `system.info` / `GET /api/v1/info`（聚合 `CollectAboutInfo()`、全量 MAC、PSRAM/SPIFFS、`Note4SysMetricsSampler::Sample()`、网络及桌面槽位）
  - [x] `desktop.list` / `desktop.upload.*` / `desktop.remove`（对接 `Note4GetPluginManager()`）
  - [x] `firmware.backup.*` / `GET /api/v1/firmware/backup`（通过 `esp_partition_read()` / `esp_flash_read()` 分块读取并计算 SHA-256）
  - [x] `logs.subscribe` / `WS /api/v1/logs/ws`（通过 `esp_log_set_vprintf()` 挂载环形缓冲向 BLE/WS 转发日志）
  - [x] `stream.push` / `stream.clear`（对接 `Note4GetTextStream().PushChunk()` / `Clear()`）

### B. 新增控制与配置指令（已实现）
- [x] **`status` 联调依赖**：复用 `system.info` / `GET /api/v1/info` 响应即可支持在线检测、RTT 与设备端 Wi-Fi/BLE 状态查询
- [x] **关机与重启**：`power.reboot` / `power.shutdown`（HTTP `POST /api/v1/power/reboot` & `shutdown`，先返回 `PowerAck` 延迟 `delay_ms` 后调用 `esp_restart()` / `Shutdown()`）
- [x] **Wi-Fi 配网管理**：`wifi.config.set` / `wifi.config.get` / `wifi.scan` / `wifi.config.clear`（HTTP `/api/v1/wifi/config` & `/api/v1/wifi/scan`，写入 `Note4ConfigStore::Save()` 并触发 `Note4WifiManager::Connect()` / `esp_wifi_scan_start()`）
- [x] **天气地点配置**：`location.set` / `location.get`（HTTP `/api/v1/location`，写入 `Note4Config::{location_name, latitude, longitude}` 并持久化到 NVS，按 `refresh_now` 触发天气刷新）
- [x] **立即刷新网络**：`network.refresh`（HTTP `POST /api/v1/network/refresh`，触发主循环或异步任务执行 `RunSyncAll(true)` / 按 `target` 选择性同步并刷新墨水屏）
