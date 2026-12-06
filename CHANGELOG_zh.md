# 版本变更日志

[English](./CHANGELOG.md) | **简体中文**

本文件记录 **code-buddy**（ESP32-S3 固件、Rust 配套 CLI 与内置 `.n4p` 桌面插件）所有已发布版本的变更记录。

格式遵循 [Keep a Changelog](https://keepachangelog.com/zh-CN/1.1.0/)，版本号遵循 [语义化版本 2.0.0（SemVer）](https://semver.org/lang/zh-CN/)。

> **版本号唯一数据源**：全项目版本号统一维护在根目录 [`VERSION`](./VERSION)，编译时自动注入 ESP-IDF 固件与 Rust CLI。发版时请使用 `python3 scripts/release.py` 一键更新版本号、生成变更日志章节并创建带更新说明的 Git Tag。

## [0.5.7] - 2026-12-06

### 修复
- 定时 Wi-Fi 同步移到后台任务，避免同步期间阻塞桌面切换和设置操作。
- 桌面切换与进出设置优先局刷，仅更新变化区域，并定期全刷以清理残影。相同画面跳过屏幕刷新。
- 定时同步结束后按画面变化更新，减少待机期间的墨水屏刷新。

## [0.5.6] - 2026-12-03

### 新增
- **桌面 2 新增 DeepSeek Desktop（`dsh`）与 Claude Desktop / Code 任务聚合支持**：扩展 `code-buddy agent init`（新增 `--dsh` / `--deepseek` / `--claude` / `--claude-desktop`，同步纳入 `--all` / `--status` / `--remove`）与本地聚合服务（`/hook/dsh`、`/hook/claude`），同时支持 **Codex**、**Antigravity**、**ZCode**、**Claude Desktop / Code** 与 **DeepSeek Desktop（`dsh`）** 共 5 款 Agent 并发监控：
  - **Claude Desktop / Code**：无损写入 `~/.claude/settings.json`（自动备份 `.code-buddy.bak`），覆盖工具执行、`AskUserQuestion`、`PermissionRequest`、`Notification`（`permission_prompt` / `elicitation_dialog` 兜底）、`Stop` 与 `StopFailure`，并自动忽略带 `agent_id` 的子 Agent 回调且不污染主会话。
  - **DeepSeek Desktop（`dsh`）**：自动生成零依赖只读 Cordis 观测插件 `~/.dsh/plugins/code-buddy-agent-monitor.mjs` 并以标记块无损注入 `~/.dsh/cordis.patch.yml`（支持 `DSH_HOME`），监听 `session/event`（`user/message`、`session/title`、`turn/start`、`tool/call`、`approval/asked`、`approval/decided`、`tool/result`、`turn/end`）并自动过滤 `delegationDepth > 0` 的子 Agent 会话。
  - **桌面 2 插件 `v1.2.0` 与固件运行时**：新增 24×24 1bpp 图标 `claude.png`（八芒星）与 `dsh.png`（鲸鱼轮廓），更新空态/离线态 5 图标居中布局并重打包更新工厂内嵌头文件 `default_desktop2_n4p.h`（刷入新版固件自动升级）；固件 `RebuildAgentSummaryVarsLocked()` 同步支持 `Claude` / `DSH` 计数，并更新 `prototype/desktop2_agent.html` 与双语文档。

### 变更
- **每日谨言按日缓存优化**：优化固件端 `online_quote` 联网策略（`note4_quote_client` 与 `Note4DesktopPlugin::Sync`），基于本地自然日（`CST-8`）校验 RAM 与 NVS（`quote_v2`）缓存新鲜度；同一天内的周期天气同步、失败重试、CLI 刷新或重启复用均直接命中缓存跳过网络请求，跨自然日后自动联网刷新一次（系统时钟尚未同步时按 24 小时单调时钟兜底）。

## [0.5.5] - 2026-12-02

### 新增
- **桌面 2 状态胶囊前置图标与内置插件自动升级**：为 `desktop2_agent`（`v1.1.0`）新增 5 枚 10×10 1bpp 状态图标（`st_approval` 锁形、`st_confirm` 问号、`st_error` 叉号、`st_running` 播放三角、`st_done` 勾选），固件 `pill` 绘制原语新增前置图标及实底/描边自动反色支持（`icon` / `icon_var` / `icon_prefix`）；`Note4PluginManager::Init()` 支持按语义版本自动将 SPIFFS 中旧版出厂桌面 2 无感升级至新版。
- **充电指示灯控制与悬浮音量浮层**：在 `zectrix_board` 中新增受控充电 LED 指示逻辑，并在 `note4_settings_ui` 中增加悬浮音量调节浮层。

### 变更
- **桌面 2「已完成」实底样式与原型/文档同步**：将「已完成（`done`）」状态胶囊统一改为与「待审批」「待确认」「异常中断」一致的黑底白字实底样式（`✓ 已完成`），「执行中」保持白底黑框描边样式（`▶ 执行中`），并调整长标题截断宽度（`max_w: 266`）避免与加宽后的状态胶囊重叠；同步更新交互原型 `prototype/desktop2_agent.html` 为实底已完成样式及 `1h2m3s` / `3m10s` / `42s` 紧凑计时格式，并刷新 `README.md` / `README_zh.md` 的桌面 2 示例截图与说明。

### 修复
- **过滤 Codex Desktop 内部占位会话**：在 `code-buddy agent serve` 中过滤缺少提示词与工作区目录的 Codex Desktop 内部后台线程，以及空提示词或字面量 `"Codex 任务"` 占位标题会话。

## [0.5.4] - 2026-12-02

### 新增
- **CLI 蓝牙 BLE 持久会话代理（`code-buddy ble-daemon`）**：通过 BLE 连接设备后在后台持续保持活跃 GATT 连接，使 `status`、`logs`、`info`、`desktop`、`stream` 与 `agent serve` 并发复用同一条链路、免去反复扫描重连；执行 `code-buddy disconnect` 时立即断开，连续 **3 分钟**无交互（可通过 `CODE_BUDDY_BLE_IDLE_SECS` 调整）自动断开省电，且日志流监听期间暂停空闲计时。
- **和风天气 Ed25519 JWT 认证**：固件端新增原生 RFC 8032 EdDSA JWT 签名认证（`iss`/`sub`/`kid`/`iat`/`exp`）与基于 PSRAM 的透明 gzip 解压，默认未激活直到通过 CLI 配置；CLI 新增 `code-buddy weather set/status/clear` 子命令（支持 PKCS#8 Ed25519 私钥解析）。
- **多 Agent 内置/非用户会话过滤**：在 `code-buddy agent serve` 中过滤 Codex Desktop 回合结束后自动生成的 `"This is an app-generated request for a suggested..."`、临时标题生成会话，以及 ZCode（上下文压缩、子 Agent、`warmup`）与 Antigravity（子 Agent、系统唤醒消息、空白 `SessionStart`）等非用户主动请求，并在终端输出灰色 `SKIP` 日志便于观察。
- 在 `cli/README.md` 补充 `code-buddy agent` 完整指令用法与 BLE 持久会话保活说明。

### 变更
- **ESP32-S3 内部 SRAM 深度优化**：将常规堆分配、部分 BSS、`Note4Canvas`、`LogHub`、墨水屏批处理缓冲、Wi-Fi/LWIP、NimBLE 协议栈及非 Flash 任务栈（`note4_cli_usb`、`note4_cli_ble`、`httpd`、`nimble_host`）全面卸载至 8MB PSRAM，精简 Wi-Fi/BLE/IRAM/mbedTLS，并引入按需拉起、10 秒空闲回收的内部 SRAM RPC 工作线程（`note4_rpc`）与纯内存 RPC 快速路径；实测 Wi-Fi + BLE + 刷屏负载下内部 SRAM 占用由 69% 降至 34%。
- **桌面 2 任务耗时紧凑格式**：将设备端运行耗时展示从 `MM:SS` 调整为与各 Agent 一致的 `5s`、`4m10s`、`1h3m2s` 格式（保留 15 秒本地局刷间隔）。
- **BLE 扫描稳定性与 `status` 延迟口径优化**：增加蓝牙适配器 `PoweredOn` 就绪等待、两阶段早停扫描（先按 128-bit Service UUID 硬件过滤，未命中再兜底无过滤扫描）及 GATT 建连重试；`code-buddy status` 改为统计真实 RPC 往返延迟并展示 BLE 持久会话保活倒计时。

### 修复
- **电池电量防回弹**：在 `zectrix_board` 中新增 `battery_estimator` 对 ADC 电压采样与电量曲线进行滤波防抖，消除放电过程中的电量百分比回弹。
- **修复 `code-buddy agent` 参数冲突崩溃**：将 `agent init/serve/emit` 的本地聚合服务参数重命名为 `--hub-host` / `--hub-port`，彻底消除与全局设备参数 `--host` / `--port` 的 `clap` 冲突 panic，并新增 `Cli::command().debug_assert()` 单元测试。
- **Wi-Fi 初始化与网络同步加固**：修复 `WIFI_AUTH_WPA2_PSK` 鉴权阈值与 PMF 配置，在 CLI RPC 中透传真实驱动错误码与断开原因；将 `refresh`/`weather` RPC 超时提升至 45s；修复 HTTPS Date 校时兜底地址、为在线谨言分配独立超时预算，并按主机缓存 AQI 403 跳过状态。

## [0.5.3] - 2026-12-02

### 新增
- 将**桌面 2 — 多 Agent 任务监控看板**（`desktop2_agent.n4p`，约 6.6 KB）直接内置到 ESP32-S3 固件中（`default_desktop2_n4p.h`）：全新刷机或从旧版固件升级时首次开机自动安装至槽位 2；若用户后续主动移除则不会重复恢复；执行「恢复出厂设置」时自动同步恢复桌面 1 与桌面 2。
- 通用化 `plugins/tools/pack_plugin.py --emit-header`，支持为任意 `.n4p` 插件自动生成对应的头文件保护宏与 C++ 符号名。

### 变更
- 精简 `README.md` 与 `README_zh.md` 中桌面 2 的启用步骤（无需再手动执行 `code-buddy desktop add`）。
- 优化 `scripts/release.py tag`（增加 `--cleanup=verbatim`），在附注 Git Tag 中完整保留 Markdown 标题格式。

## [0.5.2] - 2026-12-02

### 新增
- 通过根目录 [`VERSION`](./VERSION) 文件实现项目版本号集中管理，编译时自动注入 ESP-IDF 固件（`PROJECT_VER` / `note4_version.h`）和 Rust CLI（`cli/build.rs` -> `CB_APP_VERSION`），清理分散在各源码文件中的硬编码版本号。
- 新增中英双语版本变更日志（[`CHANGELOG_zh.md`](./CHANGELOG_zh.md) 与 [`CHANGELOG.md`](./CHANGELOG.md)），并配套发版脚本（`scripts/release.py`、`scripts/extract_changelog.py`），支持一键升版、一致性校验、创建含更新说明的附注标签（Annotated Tag）以及 CI 自动提取双语更新说明发布 GitHub Release。

### 修复
- 对齐 `code-buddy agent init` 与 `code-buddy agent serve` 中 ZCode 的 `hooks.events` 配置格式及 Antigravity `Stop` hook 数据结构。

## [0.5.1] - 2026-12-02

> 说明：该版本 Git Tag 为 `v0.51`；后续版本将严格遵循 `vX.Y.Z` 命名规范。

### 新增
- **桌面 2 — 多 Agent 任务监控看板**（`plugins/desktop2_agent` -> `plugins/dist/desktop2_agent.n4p` 及交互式原型 `prototype/desktop2_agent.html`）：内置 Codex / Antigravity / ZCode 1bpp 图标，支持按优先级置顶告警（`待审批`、`待确认`、`异常中断`、`执行中`、`已完成`）、多页翻页（每页 4 条，最多 16 条）、设备端 15 秒本地计时、超 12 条自动清理已完成任务，以及 UTF-8 按像素宽度自动省略截断。
- **CLI 多 Agent Hooks 聚合服务**：新增 `code-buddy agent init`（`--codex`、`--zcode`、`--agy`、`--all`、`--status`、`--remove`）一键配置 hooks，以及按需启动的本地状态聚合服务 `code-buddy agent serve`，通过 USB / Wi-Fi / BLE 的 `desktop.push_data` 实时推送任务状态。
- 固件插件运行时与 CLI RPC 扩展支持 `desktop.push_data` 实时推数、动态图标/状态胶囊绑定与本地分页切片。
- 新增设备实拍预览图（`docs/images/`）并完善 `README.md` / `README_zh.md` 的桌面 1 与桌面 2 说明。

### 变更
- 重构实体按键交互手势：长按 `UP`/`DOWN`（1.5 秒）切换桌面或进入负一屏，同时长按 `UP+DOWN`（3.0 秒）安全关机，短按 `UP`/`DOWN` 桌面内翻页，双击 `OK` 一键清理已完成任务（并同步回本地 Hub）。
- 移除 macOS `x86_64` CI 构建目标，并将 GitHub Actions 工作流各 Action 升级至兼容 Node 24 的版本。

### 修复
- 全面加固固件长时运行稳定性与多日电池待机续航：将 `>=4KB` 内存分配与 mbedTLS 卸载至 8MB PSRAM 并保留 64KB 内部 SRAM；启用 FreeRTOS Tickless 自动浅睡（连接 USB 时自动暂停）；启用 BLE Modem Sleep（`+3 dBm`）；为 `always_on` 模式增加 Wi-Fi 指数退避自动重连；增加 800ms 推数合并防抖与帧缓冲比对（Shadow Diff），避免无内容变化时的多余墨水屏刷新。

## [0.5.0] - 2026-12-01

### 新增
- 首次开源发布面向 Zectrix Note 4 的 **code-buddy** ESP32-S3 墨水屏桌面搭子固件（支持 `SSD2683` 4.2 英寸 400×300 墨水屏、`PCF8563` RTC、`ES8311` 音频编解码器、电池供电自锁与实体按键交互）。
- 解耦单文件 `.n4p` 桌面插件运行时、打包与校验工具（`plugins/tools/pack_plugin.py`）、带原子回退保护的事务化插件更新机制，以及默认**桌面 1 — 天气与时钟看板**（`plugins/dist/desktop1_weather.n4p`）。
- 永久保留的**负一屏**：闲置时展示实时系统资源监控（CPU、RAM、Flash、电量），接入 CLI 推流后自动切换为 UTF-8 实时文本/日志终端视图。
- 完整的设备端**设置菜单**（音量与中文整点语音播报、显示与中文字库/全局粗体、时间农历与天气、弱网退避同步、系统维护、关于设备）。
- 跨平台 **Rust 配套 CLI**（`cli/`）：支持蓝牙 BLE、Wi-Fi（mDNS + HTTP/WebSocket）与 USB 串口三通道连接，提供设备扫描连接、`.n4p` 插件管理、`logs -f` 实时日志、日志/HTTP/WS 推流、配网/定位、硬件诊断与固件备份功能。
- 配置 GitHub Actions CI/CD 工作流（`.github/workflows/build.yml`），在推送 `v*` 标签时自动构建合并固件镜像、macOS/Windows CLI 二进制与 SHA-256 校验文件并发布 GitHub Release。

[0.5.7]: https://github.com/morrle/code-buddy/compare/v0.5.6...v0.5.7
[0.5.6]: https://github.com/morrle/code-buddy/compare/v0.5.5...v0.5.6
[0.5.5]: https://github.com/morrle/code-buddy/compare/v0.5.4...v0.5.5
[0.5.4]: https://github.com/morrle/code-buddy/compare/v0.5.3...v0.5.4
[0.5.3]: https://github.com/morrle/code-buddy/compare/v0.5.2...v0.5.3
[0.5.2]: https://github.com/morrle/code-buddy/compare/v0.51...v0.5.2
[0.5.1]: https://github.com/morrle/code-buddy/compare/v0.5.0...v0.51
[0.5.0]: https://github.com/morrle/code-buddy/releases/tag/v0.5.0
