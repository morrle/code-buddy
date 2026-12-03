use std::path::PathBuf;

use clap::{Args, Parser, Subcommand, ValueEnum};

use crate::protocol::{BackupScope, RefreshTarget, TransportKind, WifiMode};

#[derive(Debug, Parser)]
#[command(
    name = "code-buddy",
    version = env!("CB_APP_VERSION"),
    about = "code-buddy 配套 CLI 工具 — 通过 USB / Wi-Fi / BLE 管理 ESP32-S3 墨水屏桌面搭子",
    long_about = "code-buddy (Zectrix Note 4) 官方配套命令行工具。\n\
支持蓝牙 BLE、Wi-Fi 与 USB 三种连接方式，提供设备发现与连接、固件备份、.n4p 桌面插件导入/替换（禁止跳号）、\
实时日志 tail -f、完整硬件与电池/资源信息查询，以及 HTTP / WebSocket / 日志流实时推流到负一屏。",
    after_help = "快速上手示例:\n  \
  code-buddy scan                                 # 扫描附近的 USB / Wi-Fi / BLE 设备\n  \
  code-buddy connect usb                          # 自动连接 USB 设备并保存为默认目标\n  \
  code-buddy connect wifi 192.168.1.42            # 通过 Wi-Fi 连接设备\n  \
  code-buddy connect ble                          # 通过蓝牙 BLE 连接设备\n  \
  code-buddy status                               # 查看 CLI 与设备端实时连接状态\n  \
  code-buddy wifi set MyWiFi MyPass               # 为设备配置 Wi-Fi 并立即联网\n  \
  code-buddy location set 广州越秀                # 配置天气地点（自动解析经纬度）\n  \
  code-buddy refresh                              # 立即刷新设备网络（校时/天气/插件）\n  \
  code-buddy reboot / shutdown                    # 重启或关闭设备\n  \
  code-buddy info                                 # 查看全部硬件信息(含MAC)与资源/电池状态\n  \
  code-buddy backup -o ./note4_backup.bin         # 备份当前固件包并生成 SHA-256 校验\n  \
  code-buddy desktop import ./my_desk.n4p -s 2    # 替换已存在的桌面 2（禁止跳号）\n  \
  code-buddy logs -f                              # 类似 tail -f 实时查看固件输出日志\n  \
  code-buddy stream log /var/log/app.log          # 推送本地日志/HTTP/WS 流到负一屏\n  \
  code-buddy agent init --all                     # 一键初始化各 Agent 的 hooks 配置\n  \
  code-buddy agent serve                          # 按需启动本地 Agent 状态聚合服务并推到桌面 2"
)]
pub struct Cli {
    #[command(flatten)]
    pub global: GlobalArgs,

    #[command(subcommand)]
    pub command: Commands,
}

/// Global transport override & formatting flags available on every subcommand.
#[derive(Debug, Clone, Args)]
pub struct GlobalArgs {
    /// 临时指定连接方式（覆盖已保存的 connect 配置）
    #[arg(short = 't', long, global = true, env = "CODE_BUDDY_TRANSPORT")]
    pub transport: Option<TransportKind>,

    /// USB 串口路径（如 /dev/cu.usbmodem1101 或 COM3）
    #[arg(long, global = true, env = "CODE_BUDDY_PORT")]
    pub port: Option<String>,

    /// USB 串口波特率
    #[arg(long, global = true, default_value_t = 115200)]
    pub baud: u32,

    /// Wi-Fi 目标地址（如 192.168.1.42 或 192.168.1.42:8080）
    #[arg(long, global = true, env = "CODE_BUDDY_HOST")]
    pub host: Option<String>,

    /// Wi-Fi 可选认证 Token
    #[arg(long, global = true, env = "CODE_BUDDY_TOKEN")]
    pub token: Option<String>,

    /// BLE 设备名称、MAC 或 UUID
    #[arg(long, global = true, env = "CODE_BUDDY_BLE_DEVICE")]
    pub ble_device: Option<String>,

    /// 单次通信超时（秒）
    #[arg(long, global = true, default_value_t = 10)]
    pub timeout: u64,

    /// 以结构化 JSON 格式输出（便于脚本解析）
    #[arg(long, global = true)]
    pub json: bool,
}

#[derive(Debug, Subcommand)]
pub enum Commands {
    /// 扫描附近可用的 USB / Wi-Fi / BLE 设备
    Scan(ScanArgs),

    /// 连接设备并保存为默认活动连接（支持 usb / wifi / ble）
    Connect(ConnectArgs),

    /// 断开当前设备连接并清除默认配置
    Disconnect,

    /// 查看当前连接状态（CLI 链路延迟、设备 Wi-Fi / BLE 状态与电量摘要）
    Status(StatusArgs),

    /// 重启设备
    Reboot(RebootArgs),

    /// 关闭设备（清屏并切断电池供电自锁，需长按实体键唤醒）
    #[command(alias = "poweroff")]
    Shutdown(ShutdownArgs),

    /// 配置设备 Wi-Fi 联网参数、扫描热点或查询 Wi-Fi 状态
    Wifi(WifiArgs),

    /// 配置设备天气所在地址与经纬度（配合天气插件使用）
    #[command(alias = "loc")]
    Location(LocationArgs),

    /// 配置与激活和风天气 JWT 认证（写入 API Host、项目 ID、凭据 ID 与 Ed25519 私钥）
    Weather(WeatherArgs),

    /// 立即触发设备网络刷新（校时、天气、谨言与桌面插件数据源）
    #[command(alias = "sync")]
    Refresh(RefreshArgs),

    /// 查看固件当前信息（全部硬件配置含 MAC、实时资源占用与电池状态）
    Info(InfoArgs),

    /// 备份设备固件包（支持运行固件 / 完整 16MB Flash / 插件分区）
    Backup(BackupArgs),

    /// 管理设备桌面插件（列表、导入/替换、删除、本地校验）
    Desktop(DesktopArgs),

    /// 类似 tail -f 形式实时查看固件输出日志
    Logs(LogsArgs),

    /// 向固件负一屏推送实时文本流（支持 HTTP / WebSocket / 日志流）
    Stream(StreamArgs),

    /// 管理 Agent（Codex / ZCode / Antigravity / Claude / DSH）Hooks 配置与本地状态聚合推送服务
    Agent(AgentArgs),

    /// 查看 CLI 版本、构建信息与支持的协议/连接方式
    Version,

    /// [内部命令] 常驻 BLE 连接代理守护进程（无交互超时自动断开）
    #[command(hide = true, name = "ble-daemon")]
    BleDaemon(BleDaemonArgs),
}

#[derive(Debug, Args)]
pub struct ScanArgs {
    /// 仅扫描 USB 串口设备
    #[arg(long)]
    pub usb: bool,

    /// 仅扫描 Wi-Fi (mDNS) 设备
    #[arg(long)]
    pub wifi: bool,

    /// 仅扫描蓝牙 BLE 设备
    #[arg(long)]
    pub ble: bool,

    /// Wi-Fi / BLE 扫描持续时长（秒）
    #[arg(short = 'd', long, default_value_t = 4)]
    pub duration: u64,
}

#[derive(Debug, Args)]
pub struct ConnectArgs {
    /// 仅保存连接配置，不执行在线握手校验
    #[arg(long)]
    pub no_verify: bool,

    #[command(subcommand)]
    pub target: ConnectTarget,
}

#[derive(Debug, Subcommand)]
pub enum ConnectTarget {
    /// 通过 USB-Serial/JTAG 连接（省略串口时自动识别 ESP32-S3 VID 0x303A）
    Usb {
        /// 串口路径（如 /dev/cu.usbmodem1101），留空自动探测
        port: Option<String>,
        /// 波特率（默认 115200）
        #[arg(long, default_value_t = 115200)]
        baud: u32,
    },
    /// 通过 Wi-Fi HTTP/WebSocket 连接（如 192.168.1.42 或 code-buddy.local:8080）
    Wifi {
        /// 设备 IP 或主机名（可带 :port，默认端口 8080）
        host: String,
        /// 可选 Bearer 认证 Token
        #[arg(long)]
        token: Option<String>,
    },
    /// 通过蓝牙 BLE GATT 连接（省略名称时自动连接扫描到的首个 code-buddy 设备）
    Ble {
        /// 设备名称、MAC 地址或系统外设 ID（可选）
        device: Option<String>,
    },
}

#[derive(Debug, Args)]
pub struct StatusArgs {
    /// 持续刷新连接状态（默认每 3 秒一次）
    #[arg(short = 'w', long, num_args = 0..=1, default_missing_value = "3")]
    pub watch: Option<u64>,
}

#[derive(Debug, Args)]
pub struct RebootArgs {
    /// 固件响应后延迟多少毫秒再重启（默认 200ms，保证响应完整发出）
    #[arg(long, default_value_t = 200)]
    pub delay_ms: u32,
}

#[derive(Debug, Args)]
pub struct ShutdownArgs {
    /// 跳过交互确认直接执行关机
    #[arg(short = 'y', long)]
    pub yes: bool,

    /// 固件响应后延迟多少毫秒再关机（默认 200ms）
    #[arg(long, default_value_t = 200)]
    pub delay_ms: u32,
}

#[derive(Debug, Args)]
pub struct WifiArgs {
    #[command(subcommand)]
    pub action: WifiAction,
}

#[derive(Debug, Subcommand)]
pub enum WifiAction {
    /// 配置设备 Wi-Fi 名称与密码，写入 NVS 并立即联网
    Set {
        /// Wi-Fi SSID（最长 32 字节）
        ssid: String,

        /// Wi-Fi 密码（最长 64 字节；开放热点可省略或配合 `--open`）
        password: Option<String>,

        /// 明确指定为无密码开放热点
        #[arg(long)]
        open: bool,

        /// Wi-Fi 运行模式（on-demand 按需省电 / always-on 常连 / offline 离线）
        #[arg(short = 'm', long, value_enum)]
        mode: Option<WifiMode>,

        /// 周期网络同步间隔（分钟，最小 5）
        #[arg(short = 'i', long)]
        interval: Option<u16>,

        /// 是否开启待机联网（true / false）
        #[arg(long)]
        standby_net: Option<bool>,

        /// 仅保存配置，不立即尝试联网
        #[arg(long)]
        no_connect: bool,
    },

    /// 查询设备当前已保存的 Wi-Fi 配置与实时联网状态
    #[command(alias = "get")]
    Status,

    /// 请求设备扫描周围 2.4GHz Wi-Fi 热点列表
    Scan,

    /// 清除设备已保存的 Wi-Fi 凭据并断开连接
    Clear,
}

#[derive(Debug, Args)]
pub struct LocationArgs {
    #[command(subcommand)]
    pub action: LocationAction,
}

#[derive(Debug, Subcommand)]
pub enum LocationAction {
    /// 设置设备天气所在地址（省略经纬度时自动匹配内置城市库或 Open-Meteo 地理编码）
    Set {
        /// 显示在桌面天气上的地点名称（如 广州越秀 / 北京朝阳 / 上海徐汇，最多 47 字节）
        name: String,

        /// 纬度（-90.0 ~ 90.0，可选；与 `--lon` 同时指定时离线生效）
        #[arg(long, allow_hyphen_values = true)]
        lat: Option<f64>,

        /// 经度（-180.0 ~ 180.0，可选；与 `--lat` 同时指定时离线生效）
        #[arg(long, allow_hyphen_values = true)]
        lon: Option<f64>,

        /// 仅保存地址，不立即触发天气刷新
        #[arg(long)]
        no_sync: bool,
    },

    /// 查询设备当前已配置的天气地址与经纬度
    #[command(alias = "status")]
    Get,

    /// 搜索城市或地址的经纬度坐标（支持离线内置城市库与 Open-Meteo 地理编码）
    Search {
        /// 城市或区域关键字（如 深圳、杭州西湖、Tokyo）
        query: String,
    },
}

#[derive(Debug, Args)]
pub struct RefreshArgs {
    /// 刷新范围：all(全部) / time(校时) / weather(天气) / plugins(桌面插件)
    #[arg(short = 'T', long, value_enum, default_value_t = RefreshTarget::All)]
    pub target: RefreshTarget,

    /// 仅更新数据缓存，不立即触发墨水屏全刷
    #[arg(long)]
    pub no_render: bool,
}

#[derive(Debug, Args)]
pub struct WeatherArgs {
    #[command(subcommand)]
    pub action: WeatherAction,
}

#[derive(Debug, Subcommand)]
pub enum WeatherAction {
    /// 配置和风天气 JWT 凭据并激活天气服务（公钥上传和风控制台，私钥传给设备）
    Set {
        /// 和风天气专属 API Host（控制台「设置」页查看，如 xxxx.re.qweatherapi.com）
        #[arg(long = "api-host")]
        api_host: String,

        /// 和风天气开发者 ID（控制台「设置」页查看，对应 JWT Payload 的 `iss`）
        #[arg(long = "developer-id", alias = "iss")]
        developer_id: String,

        /// 和风天气项目 ID（控制台「项目管理」查看，对应 JWT Payload 的 `sub`）
        #[arg(long = "project-id", alias = "sub")]
        project_id: String,

        /// 和风天气凭据 ID（上传公钥后生成，对应 JWT Header 的 `kid`）
        #[arg(long = "key-id", alias = "kid")]
        key_id: String,

        /// Ed25519 私钥文件路径（如 ./ed25519-private.pem，也可直接传 PEM 内容或 64 位 hex）
        #[arg(long = "private-key", short = 'k')]
        private_key: String,

        /// 仅保存配置，不立即触发联网拉取天气
        #[arg(long)]
        no_sync: bool,
    },
    /// 查看当前和风天气 JWT 激活状态与配置
    #[command(alias = "get")]
    Status,
    /// 清除和风天气 JWT 凭据并停用天气联网同步
    Clear,
}

#[derive(Debug, Args)]
pub struct InfoArgs {
    /// 持续刷新设备信息（默认每 3 秒一次，类似 watch）
    #[arg(short = 'w', long, num_args = 0..=1, default_missing_value = "3")]
    pub watch: Option<u64>,
}

#[derive(Debug, Clone, Copy, ValueEnum)]
pub enum BackupMode {
    /// 自动选择（USB full 默认走 esptool，其余走固件 RPC/HTTP/BLE）
    Auto,
    /// 通过固件协议流式读取（无需重启进入 Bootloader）
    Rpc,
    /// 通过 esptool 底层读取 SPI Flash（仅 USB 可用，适合整片 16MB 备份）
    Esptool,
}

#[derive(Debug, Args)]
pub struct BackupArgs {
    /// 备份输出文件路径（默认自动按时间命名）
    #[arg(short = 'o', long)]
    pub output: Option<PathBuf>,

    /// 备份范围：running(当前固件) / full(完整16MB) / assets(插件区) / ota0 / ota1 / nvs
    #[arg(short = 's', long, value_enum, default_value_t = BackupScope::Running)]
    pub scope: BackupScope,

    /// 备份传输方式（auto / rpc / esptool）
    #[arg(short = 'm', long, value_enum, default_value_t = BackupMode::Auto)]
    pub mode: BackupMode,

    /// esptool 读取 Flash 波特率
    #[arg(long, default_value_t = 921600)]
    pub flash_baud: u32,

    /// 不生成配套的 .sha256 校验文件
    #[arg(long)]
    pub no_checksum_file: bool,
}

#[derive(Debug, Args)]
pub struct DesktopArgs {
    #[command(subcommand)]
    pub action: DesktopAction,
}

#[derive(Debug, Subcommand)]
pub enum DesktopAction {
    /// 列出设备当前已安装的全部桌面槽位
    #[command(alias = "ls")]
    List,

    /// 导入新桌面或替换已有桌面（禁止跳号，如存在桌面 1 和 2 时不能指定桌面 5）
    #[command(aliases = ["push", "add"])]
    Import {
        /// `.n4p` 插件文件路径，或包含 `manifest.json` 的插件源码目录
        path: PathBuf,

        /// 目标桌面编号（1..=8）。省略时顺序追加；指定已有编号时原地事务替换；禁止跳号
        #[arg(short = 's', long)]
        slot: Option<usize>,

        /// 仅执行本地校验与槽位规则预检，不实际写入设备
        #[arg(long)]
        dry_run: bool,
    },

    /// 删除指定桌面槽位（禁止删除最后一个桌面）
    #[command(alias = "rm")]
    Remove {
        /// 要删除的桌面编号（1..=8）
        slot: usize,
    },

    /// 离线校验并查看本地 `.n4p` 插件包或源码目录元数据（无需连接设备）
    #[command(alias = "verify")]
    Inspect {
        /// `.n4p` 文件路径或插件源码目录
        path: PathBuf,
    },
}

#[derive(Debug, Args)]
pub struct LogsArgs {
    /// 持续跟踪新日志输出（默认开启，类似 tail -f）
    #[arg(short = 'f', long, default_value_t = true, action = clap::ArgAction::SetTrue)]
    pub follow: bool,

    /// 仅拉取已有日志后退出（关闭持续跟踪）
    #[arg(long)]
    pub no_follow: bool,

    /// 初始拉取的历史日志行数
    #[arg(short = 'n', long, default_value_t = 50)]
    pub lines: usize,

    /// 按最低日志级别过滤（E / W / I / D / V）
    #[arg(short = 'l', long)]
    pub level: Option<char>,

    /// 按 ESP-IDF 日志 Tag 过滤（如 note4_app）
    #[arg(long)]
    pub tag: Option<String>,

    /// 按关键字或正则表达式过滤日志内容
    #[arg(short = 'g', long)]
    pub grep: Option<String>,

    /// 在每行前附加本机时间前缀
    #[arg(long)]
    pub timestamps: bool,

    /// 原始输出（不做着色格式化）
    #[arg(long)]
    pub raw: bool,
}

#[derive(Debug, Args)]
pub struct StreamArgs {
    #[command(subcommand)]
    pub source: StreamSource,
}

#[derive(Debug, Clone, Copy, ValueEnum)]
pub enum HttpStreamMode {
    /// 根据响应 Content-Type 自动判断（SSE/流式响应持续读取，其余按间隔轮询）
    Auto,
    /// 持续读取 HTTP 分块流 / SSE (`text/event-stream`)
    Stream,
    /// 按固定间隔轮询 HTTP 接口并推送结果
    Poll,
}

#[derive(Debug, Subcommand)]
pub enum StreamSource {
    /// 推送本地日志文件（tail -f）、标准输入管道或子命令实时输出到固件负一屏
    Log {
        /// 本地日志文件路径；省略或传入 `-` 表示从标准输入(stdin)读取
        file: Option<PathBuf>,

        /// 直接运行命令并将其 stdout/stderr 实时推送到设备（如 `--exec "cargo test"`）
        #[arg(short = 'e', long)]
        exec: Option<String>,

        /// 负一屏顶部显示的流来源标题
        #[arg(short = 'l', long, default_value = "LOG STREAM")]
        label: String,

        /// 读取文件时从文件开头开始（默认从文件末尾跟踪新日志）
        #[arg(long)]
        from_start: bool,

        /// 批量合并推送间隔（毫秒，默认 250ms，匹配墨水屏刷新节流）
        #[arg(long, default_value_t = 250)]
        flush_ms: u64,

        /// 保留 ANSI 字符而不清理（默认自动剥离 ANSI 颜色码以保证墨水屏清晰显示）
        #[arg(long)]
        keep_ansi: bool,
    },

    /// 推送 HTTP / SSE 响应流或定时轮询 REST 接口到固件负一屏
    Http {
        /// 目标 HTTP/HTTPS URL
        url: String,

        /// 推流模式（auto / stream / poll）
        #[arg(short = 'm', long, value_enum, default_value_t = HttpStreamMode::Auto)]
        mode: HttpStreamMode,

        /// HTTP 请求方法（GET / POST 等）
        #[arg(short = 'X', long, default_value = "GET")]
        method: String,

        /// 自定义请求头（可重复，如 `-H "Authorization: Bearer xxx"`）
        #[arg(short = 'H', long = "header")]
        headers: Vec<String>,

        /// 可选请求体内容
        #[arg(short = 'd', long)]
        body: Option<String>,

        /// 轮询模式刷新间隔（秒）
        #[arg(short = 'i', long, default_value_t = 5)]
        interval: u64,

        /// 可选 JSON 点分提取路径（如 `data.price` 或 `items.0.title`）
        #[arg(long)]
        json_path: Option<String>,

        /// 负一屏顶部显示的流来源标题
        #[arg(short = 'l', long, default_value = "HTTP STREAM")]
        label: String,

        /// 批量合并推送间隔（毫秒）
        #[arg(long, default_value_t = 250)]
        flush_ms: u64,
    },

    /// 推送 WebSocket (`ws://` / `wss://`) 实时文本流到固件负一屏
    #[command(alias = "websocket")]
    Ws {
        /// 目标 WebSocket URL（如 wss://stream.example.com/ws）
        url: String,

        /// 自定义握手请求头（可重复）
        #[arg(short = 'H', long = "header")]
        headers: Vec<String>,

        /// 连接成功后自动发送的初始订阅消息（如 JSON 字符串）
        #[arg(long)]
        send: Option<String>,

        /// 可选 JSON 点分提取路径（仅推送提取出的字段）
        #[arg(long)]
        json_path: Option<String>,

        /// 负一屏顶部显示的流来源标题
        #[arg(short = 'l', long, default_value = "WS STREAM")]
        label: String,

        /// 断线后自动重连
        #[arg(long, default_value_t = true)]
        reconnect: bool,

        /// 批量合并推送间隔（毫秒）
        #[arg(long, default_value_t = 250)]
        flush_ms: u64,
    },

    /// 一次性推送一段纯文本到固件负一屏
    Text {
        /// 要推送的 UTF-8 文本内容
        message: String,

        /// 负一屏顶部显示的流来源标题
        #[arg(short = 'l', long, default_value = "CLI TEXT")]
        label: String,
    },

    /// 清空固件负一屏当前文本流，恢复为硬件资源监控视图
    Clear,
}

#[derive(Debug, Args)]
pub struct AgentArgs {
    #[command(subcommand)]
    pub command: AgentCommand,
}

#[derive(Debug, Subcommand)]
pub enum AgentCommand {
    /// 一键初始化（或卸载/查看）Codex / ZCode / Antigravity / Claude / DSH 的 Hooks 配置
    Init(AgentInitArgs),

    /// 启动本机轻量 Agent 状态聚合服务（默认不开启），实时推送多 Agent 任务到桌面 2
    #[command(alias = "hub")]
    Serve(AgentServeArgs),

    /// [内部命令] 由各 Agent Hooks 调用，将 stdin 事件快速上报给本地聚合服务
    #[command(hide = true)]
    Emit(AgentEmitArgs),
}

#[derive(Debug, Args)]
pub struct AgentInitArgs {
    /// 初始化 OpenAI Codex (Desktop / CLI) 全局 ~/.codex/hooks.json
    #[arg(long)]
    pub codex: bool,

    /// 初始化 ZCode CLI 全局 ~/.zcode/cli/config.json 中的 hooks
    #[arg(long)]
    pub zcode: bool,

    /// 初始化 Antigravity 全局 ~/.gemini/config/hooks.json
    #[arg(long, alias = "antigravity")]
    pub agy: bool,

    /// 初始化 Claude Desktop / Claude Code 全局 ~/.claude/settings.json 中的 hooks
    #[arg(long, aliases = ["claude-desktop", "claude-code"])]
    pub claude: bool,

    /// 初始化 DeepSeek Desktop (dsh) 全局 ~/.dsh/cordis.patch.yml 与监控插件
    #[arg(long, aliases = ["deepseek", "deepseek-desktop"])]
    pub dsh: bool,

    /// 同时初始化全部支持的 Agent（Codex + ZCode + Antigravity + Claude + DSH）
    #[arg(long)]
    pub all: bool,

    /// 卸载已写入的 code-buddy Hook 条目（保留用户原有其他 Hook）
    #[arg(long)]
    pub remove: bool,

    /// 仅查看当前各 Agent Hook 的初始化状态，不修改任何文件
    #[arg(long)]
    pub status: bool,

    /// 本地聚合服务监听地址（写入 Hook 上报目标）
    #[arg(long = "hub-host", default_value = "127.0.0.1")]
    pub hub_host: String,

    /// 本地聚合服务监听端口（写入 Hook 上报目标）
    #[arg(long = "hub-port", default_value_t = 17890)]
    pub hub_port: u16,

    /// 手动指定 code-buddy 可执行文件路径（默认使用当前 CLI 绝对路径）
    #[arg(long)]
    pub bin: Option<String>,
}

#[derive(Debug, Args)]
pub struct AgentServeArgs {
    /// 聚合服务绑定地址（默认仅监听本机回环）
    #[arg(long = "hub-host", default_value = "127.0.0.1")]
    pub hub_host: String,

    /// 聚合服务 HTTP/WebSocket 监听端口
    #[arg(long = "hub-port", default_value_t = 17890)]
    pub hub_port: u16,

    /// 目标桌面插件 ID（默认 desktop2_agent）
    #[arg(long, default_value = "desktop2_agent")]
    pub plugin_id: String,

    /// 可选：按 1-based 桌面槽位号推送（当设备未匹配 plugin_id 时兜底）
    #[arg(short = 's', long)]
    pub slot: Option<usize>,

    /// 向设备发送心跳校准的间隔秒数（用于保持设备本地 15s 计时校准与 HUB 在线态）
    #[arg(long, default_value_t = 45)]
    pub heartbeat: u64,

    /// 「已完成」任务在看板上的保留秒数，超时自动归档移除
    #[arg(long, default_value_t = 180)]
    pub done_ttl: u64,

    /// 仅运行本地 HTTP/WS 聚合服务，不主动推送到硬件设备（适合调试或配合 stream ws）
    #[arg(long)]
    pub no_device: bool,

    /// 启动时预置 10 条多状态示例任务（3 页），便于直接验证设备翻页与本地计时
    #[arg(long)]
    pub demo: bool,
}

#[derive(Debug, Args)]
pub struct AgentEmitArgs {
    /// 来源 Agent 标识（codex / zcode / agy / claude / dsh）
    #[arg(long)]
    pub agent: String,

    /// Hook 事件名称（如 PermissionRequest / PreToolUse / Stop）
    #[arg(long)]
    pub event: String,

    /// 本地聚合服务地址
    #[arg(long = "hub-host", default_value = "127.0.0.1")]
    pub hub_host: String,

    /// 本地聚合服务端口
    #[arg(long = "hub-port", default_value_t = 17890)]
    pub hub_port: u16,

    /// 可选：退出前向 stdout 打印指定 JSON（如 Antigravity 要求的 {} 或 {"decision":"allow"}）
    #[arg(long)]
    pub stdout_json: Option<String>,
}

#[derive(Debug, Args)]
pub struct BleDaemonArgs {
    /// 目标 BLE 设备名称、MAC 或 UUID
    #[arg(long)]
    pub target: Option<String>,

    /// 无交互自动断开超时秒数（默认 180 秒 = 3 分钟）
    #[arg(long, default_value_t = 180)]
    pub idle_secs: u64,

    /// 首次扫描与建连超时秒数
    #[arg(long, default_value_t = 10)]
    pub connect_timeout: u64,

    /// 状态文件路径（默认与 config.toml 同目录）
    #[arg(long)]
    pub state_file: Option<PathBuf>,

    /// 启动握手标记文件路径（内部使用）
    #[arg(long)]
    pub startup_file: Option<PathBuf>,
}

#[cfg(test)]
mod tests {
    use super::*;
    use clap::CommandFactory;

    #[test]
    fn cli_definition_has_no_clap_conflicts() {
        Cli::command().debug_assert();
    }

    #[test]
    fn agent_subcommands_parse_without_global_flag_collision() {
        let parsed = Cli::try_parse_from(["code-buddy", "agent", "init", "--all"]).unwrap();
        assert!(parsed.global.host.is_none());
        assert!(parsed.global.port.is_none());
        match parsed.command {
            Commands::Agent(AgentArgs {
                command: AgentCommand::Init(init),
            }) => {
                assert!(init.all);
                assert_eq!(init.hub_host, "127.0.0.1");
                assert_eq!(init.hub_port, 17890);
            }
            other => panic!("unexpected command: {other:?}"),
        }

        let serve = Cli::try_parse_from([
            "code-buddy",
            "--host",
            "192.168.1.42",
            "agent",
            "serve",
            "--hub-port",
            "18000",
            "--demo",
        ])
        .unwrap();
        assert_eq!(serve.global.host.as_deref(), Some("192.168.1.42"));
        match serve.command {
            Commands::Agent(AgentArgs {
                command: AgentCommand::Serve(s),
            }) => {
                assert_eq!(s.hub_host, "127.0.0.1");
                assert_eq!(s.hub_port, 18000);
                assert!(s.demo);
            }
            other => panic!("unexpected command: {other:?}"),
        }

        let emit = Cli::try_parse_from([
            "code-buddy",
            "agent",
            "emit",
            "--agent",
            "codex",
            "--event",
            "Stop",
            "--hub-host",
            "127.0.0.1",
            "--hub-port",
            "17890",
        ])
        .unwrap();
        assert!(emit.global.host.is_none());
        assert!(emit.global.port.is_none());

        let init_new = Cli::try_parse_from([
            "code-buddy",
            "agent",
            "init",
            "--claude-desktop",
            "--deepseek",
        ])
        .unwrap();
        match init_new.command {
            Commands::Agent(AgentArgs {
                command: AgentCommand::Init(init),
            }) => {
                assert!(init.claude);
                assert!(init.dsh);
                assert!(!init.all);
            }
            other => panic!("unexpected command: {other:?}"),
        }
    }
}
