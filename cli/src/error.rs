use thiserror::Error;

#[derive(Debug, Error)]
pub enum CliError {
    #[error("未配置或未连接设备。请先运行 `code-buddy connect <usb|wifi|ble>`，或通过 `--transport` 指定连接方式")]
    NotConnected,

    #[error("传输层错误 ({transport}): {message}")]
    Transport {
        transport: &'static str,
        message: String,
    },

    #[error("设备返回错误 [{code}]: {message}")]
    Device { code: String, message: String },

    #[error("通信超时: {0}")]
    Timeout(String),

    #[error("协议解析失败: {0}")]
    Protocol(String),

    #[error("无效的 .n4p 插件包: {0}")]
    InvalidN4p(String),

    #[error("桌面槽位编号无效: 桌面编号从 1 开始，负一屏为系统永久保留页面，不能被覆盖")]
    InvalidSlotZero,

    #[error("桌面槽位超出上限: 请求桌面 {requested}，固件最多支持 {max} 个桌面")]
    SlotExceedsMax { requested: usize, max: usize },

    #[error(
        "不允许跳号导入桌面: 当前已存在桌面 1..={existing_count}，不能指定推送到桌面 {requested}（可指定替换已有位置 1..={existing_count}，或顺序导入到桌面 {next_slot}）"
    )]
    SlotSkipNotAllowed {
        requested: usize,
        existing_count: usize,
        next_slot: usize,
    },

    #[error(
        "桌面槽位已满 ({existing_count}/{max}): 请使用 `--slot <1..={max}>` 指定替换已有桌面"
    )]
    SlotLimitReached { existing_count: usize, max: usize },

    #[error("推流内容不是有效的可打印 UTF-8 文本（固件负一屏拒绝二进制/控制字符）: {0}")]
    InvalidTextStream(String),

    #[error("配置文件错误: {0}")]
    Config(String),

    #[error("外部工具不可用: {0}")]
    ExternalTool(String),

    #[error("IO 错误: {0}")]
    Io(#[from] std::io::Error),
}

pub type Result<T> = std::result::Result<T, CliError>;
