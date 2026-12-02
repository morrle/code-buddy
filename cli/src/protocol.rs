use serde::{Deserialize, Serialize};
use serde_json::Value;
use uuid::Uuid;

use crate::error::{CliError, Result};

/// Wire protocol version shared between CLI and ESP32-S3 firmware.
pub const PROTOCOL_VERSION: &str = "1.0";

/// ESP32-S3 native USB-Serial/JTAG identifiers (Zectrix Note 4).
pub const ESP32S3_USB_VID: u16 = 0x303A;
pub const ESP32S3_USB_PID: u16 = 0x1001;
pub const DEFAULT_USB_BAUD: u32 = 115_200;

/// Wi-Fi HTTP/WebSocket default endpoint port and mDNS service type.
pub const DEFAULT_WIFI_PORT: u16 = 8080;
pub const MDNS_SERVICE_TYPE: &str = "_codebuddy._tcp.local.";

/// USB framed RPC line prefix (multiplexed cleanly alongside raw ESP-IDF logs).
pub const USB_RPC_PREFIX: &str = "@CB1:";

/// BLE GATT Service & Characteristics UUIDs for code-buddy.
///
/// Namespace: c0de000X-b0dd-4e04-a530-4e4f54453400 ("CODE ... NOTE4")
pub const BLE_SERVICE_UUID: Uuid = Uuid::from_u128(0xc0de0001_b0dd_4e04_a530_4e4f54453400);
pub const BLE_CHAR_RPC_RX_UUID: Uuid = Uuid::from_u128(0xc0de0002_b0dd_4e04_a530_4e4f54453400);
pub const BLE_CHAR_RPC_TX_UUID: Uuid = Uuid::from_u128(0xc0de0003_b0dd_4e04_a530_4e4f54453400);
pub const BLE_CHAR_LOG_TX_UUID: Uuid = Uuid::from_u128(0xc0de0004_b0dd_4e04_a530_4e4f54453400);
pub const BLE_CHAR_STREAM_RX_UUID: Uuid = Uuid::from_u128(0xc0de0005_b0dd_4e04_a530_4e4f54453400);

/// BLE frame flags for chunked RPC transport over GATT MTU.
pub const BLE_FRAME_START: u8 = 0x01;
pub const BLE_FRAME_END: u8 = 0x02;

/// Transport selection enum shared across CLI, config, and transport factory.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize, clap::ValueEnum)]
#[serde(rename_all = "lowercase")]
pub enum TransportKind {
    Usb,
    Wifi,
    Ble,
}

impl std::fmt::Display for TransportKind {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            TransportKind::Usb => write!(f, "usb"),
            TransportKind::Wifi => write!(f, "wifi"),
            TransportKind::Ble => write!(f, "ble"),
        }
    }
}

/// Discovered device entry returned by `code-buddy scan`.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct DiscoveredDevice {
    pub transport: TransportKind,
    pub name: String,
    pub address: String,
    pub details: String,
    pub rssi: Option<i16>,
    pub recommended: bool,
}

/// Unified JSON-RPC request envelope (used across USB serial & BLE GATT).
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct RpcRequest {
    pub id: u64,
    pub method: String,
    #[serde(default)]
    pub params: Value,
}

/// Unified JSON-RPC error payload.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct RpcError {
    pub code: String,
    pub message: String,
}

/// Unified JSON-RPC response envelope.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct RpcResponse {
    pub id: u64,
    pub ok: bool,
    #[serde(default)]
    pub result: Value,
    #[serde(default)]
    pub error: Option<RpcError>,
}

impl RpcResponse {
    pub fn into_result(self) -> Result<Value> {
        if self.ok {
            Ok(self.result)
        } else if let Some(err) = self.error {
            Err(CliError::Device {
                code: err.code,
                message: err.message,
            })
        } else {
            Err(CliError::Device {
                code: "UNKNOWN".to_string(),
                message: "device returned ok=false without error details".to_string(),
            })
        }
    }
}

/// Encode an RPC request into a framed USB line (`@CB1:{...}\n`).
pub fn encode_usb_frame(req: &RpcRequest) -> Result<String> {
    let json = serde_json::to_string(req).map_err(|e| CliError::Protocol(e.to_string()))?;
    Ok(format!("{USB_RPC_PREFIX}{json}\n"))
}

/// Attempt to parse a USB serial line as an RPC response frame.
/// Returns `Ok(None)` if the line is a regular ESP-IDF log line.
pub fn try_decode_usb_frame(line: &str) -> Result<Option<RpcResponse>> {
    let trimmed = line.trim_end_matches(&['\r', '\n'][..]);
    if let Some(payload) = trimmed.strip_prefix(USB_RPC_PREFIX) {
        let resp: RpcResponse =
            serde_json::from_str(payload).map_err(|e| CliError::Protocol(e.to_string()))?;
        Ok(Some(resp))
    } else {
        Ok(None)
    }
}

/// Fragment a serialized RPC payload into BLE GATT frames sized to `max_chunk_payload`.
/// Frame header: `[flags: u8][seq: u16 LE][len: u16 LE][payload bytes...]`.
pub fn encode_ble_frames(payload: &[u8], max_payload_per_frame: usize) -> Vec<Vec<u8>> {
    let chunk_size = max_payload_per_frame.max(16);
    if payload.is_empty() {
        let mut frame = Vec::with_capacity(5);
        frame.push(BLE_FRAME_START | BLE_FRAME_END);
        frame.extend_from_slice(&0u16.to_le_bytes());
        frame.extend_from_slice(&0u16.to_le_bytes());
        return vec![frame];
    }

    let chunks: Vec<&[u8]> = payload.chunks(chunk_size).collect();
    let total = chunks.len();
    chunks
        .into_iter()
        .enumerate()
        .map(|(idx, chunk)| {
            let mut flags = 0u8;
            if idx == 0 {
                flags |= BLE_FRAME_START;
            }
            if idx + 1 == total {
                flags |= BLE_FRAME_END;
            }
            let mut frame = Vec::with_capacity(5 + chunk.len());
            frame.push(flags);
            frame.extend_from_slice(&(idx as u16).to_le_bytes());
            frame.extend_from_slice(&(chunk.len() as u16).to_le_bytes());
            frame.extend_from_slice(chunk);
            frame
        })
        .collect()
}

/// Stateful reassembler for incoming BLE GATT RPC frames.
#[derive(Debug, Default)]
pub struct BleFrameReassembler {
    buffer: Vec<u8>,
    expected_seq: u16,
    in_progress: bool,
}

impl BleFrameReassembler {
    pub fn push(&mut self, frame: &[u8]) -> Result<Option<Vec<u8>>> {
        if frame.len() < 5 {
            return Err(CliError::Protocol("BLE frame shorter than 5-byte header".into()));
        }
        let flags = frame[0];
        let seq = u16::from_le_bytes([frame[1], frame[2]]);
        let len = u16::from_le_bytes([frame[3], frame[4]]) as usize;
        if frame.len() < 5 + len {
            return Err(CliError::Protocol(format!(
                "BLE frame truncated: header len={len}, actual={}",
                frame.len() - 5
            )));
        }
        let body = &frame[5..5 + len];

        if (flags & BLE_FRAME_START) != 0 {
            self.buffer.clear();
            self.expected_seq = 0;
            self.in_progress = true;
        }
        if !self.in_progress {
            return Err(CliError::Protocol("unexpected BLE continuation frame".into()));
        }
        if seq != self.expected_seq {
            self.in_progress = false;
            self.buffer.clear();
            return Err(CliError::Protocol(format!(
                "BLE frame out of order: expected seq {}, got {}",
                self.expected_seq, seq
            )));
        }
        self.buffer.extend_from_slice(body);
        self.expected_seq = self.expected_seq.wrapping_add(1);

        if (flags & BLE_FRAME_END) != 0 {
            self.in_progress = false;
            let completed = std::mem::take(&mut self.buffer);
            Ok(Some(completed))
        } else {
            Ok(None)
        }
    }
}

/// Comprehensive device information returned by `system.info` / `GET /api/v1/info`.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct DeviceInfo {
    pub firmware: FirmwareInfo,
    pub hardware: HardwareInfo,
    pub resources: ResourceUsage,
    pub network: NetworkStatus,
    pub desktops: DesktopSummary,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct FirmwareInfo {
    pub app_name: String,
    pub version: String,
    pub idf_version: String,
    pub build_time: String,
    pub protocol_version: String,
    pub running_partition: String,
    pub uptime_secs: u64,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct HardwareInfo {
    pub board: String,
    pub chip_model: String,
    pub chip_revision: String,
    pub cpu_cores: u8,
    pub cpu_freq_mhz: u32,
    pub mac_wifi_sta: String,
    pub mac_wifi_ap: String,
    pub mac_ble: String,
    pub mac_base: String,
    pub flash_mb: u32,
    pub flash_mode: String,
    pub psram_mb: u32,
    pub psram_mode: String,
    pub display: String,
    pub rtc_ok: bool,
    pub rtc_time: Option<String>,
    pub audio_codec: String,
    pub nfc_ok: bool,
    pub usb_interface: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ResourceUsage {
    pub cpu_percent: u8,
    pub ram_used_kb: u32,
    pub ram_total_kb: u32,
    pub ram_min_free_kb: u32,
    pub ram_percent: u8,
    pub psram_used_kb: u32,
    pub psram_total_kb: u32,
    pub psram_percent: u8,
    pub disk_used_kb: u32,
    pub disk_total_kb: u32,
    pub disk_percent: u8,
    pub spiffs_used_kb: u32,
    pub spiffs_total_kb: u32,
    pub spiffs_percent: u8,
    pub battery: BatteryInfo,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct BatteryInfo {
    pub valid: bool,
    pub percent: u8,
    pub voltage_mv: u16,
    pub charging: bool,
    pub full: bool,
    pub usb_powered: bool,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct NetworkStatus {
    pub wifi_connected: bool,
    pub wifi_ssid: Option<String>,
    pub ip: Option<String>,
    pub rssi: Option<i8>,
    pub channel: Option<u8>,
    pub ble_enabled: bool,
    pub ble_name: Option<String>,
    pub ble_connected: bool,
    pub cli_connected: bool,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct DesktopSummary {
    pub max_slots: usize,
    /// Active desktop slot (1-based; 0 indicates Minus-One screen).
    pub active_slot: usize,
    pub slots: Vec<DesktopSlotInfo>,
}

/// Information for a single installed desktop slot (1-based user slot numbering).
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct DesktopSlotInfo {
    /// 1-based desktop slot index (1..=8).
    pub slot: usize,
    pub id: String,
    pub name: String,
    pub version: String,
    pub crc32: u32,
    pub package_size: usize,
}

/// Result returned when importing/replacing a desktop plugin.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct DesktopImportResult {
    pub slot: usize,
    pub replaced: bool,
    pub id: String,
    pub name: String,
    pub version: String,
    pub crc32: u32,
    pub package_size: usize,
}

/// Firmware backup scope options.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize, clap::ValueEnum)]
#[serde(rename_all = "lowercase")]
pub enum BackupScope {
    /// Active running OTA firmware image (ota_0 or ota_1).
    Running,
    /// Full 16 MB SPI Flash dump (bootloader + partition table + OTA + SPIFFS; USB esptool).
    Full,
    /// SPIFFS desktop plugins partition (`assets`, 5.875 MB).
    Assets,
    /// OTA slot 0 partition (`ota_0`, 5 MB).
    Ota0,
    /// OTA slot 1 partition (`ota_1`, 5 MB).
    Ota1,
    /// NVS settings partition (`nvs`, 24 KB).
    Nvs,
}

impl BackupScope {
    pub fn as_str(&self) -> &'static str {
        match self {
            BackupScope::Running => "running",
            BackupScope::Full => "full",
            BackupScope::Assets => "assets",
            BackupScope::Ota0 => "ota0",
            BackupScope::Ota1 => "ota1",
            BackupScope::Nvs => "nvs",
        }
    }

    /// Flash offset and size from `firmware/partitions.csv` (16 MB layout).
    pub fn flash_region(&self) -> Option<(u32, u32)> {
        match self {
            BackupScope::Full => Some((0x0000_0000, 0x0100_0000)), // 16 MB
            BackupScope::Nvs => Some((0x0000_9000, 0x0000_6000)),  // 24 KB
            BackupScope::Ota0 => Some((0x0002_0000, 0x0050_0000)), // 5 MB
            BackupScope::Ota1 => Some((0x0052_0000, 0x0050_0000)), // 5 MB
            BackupScope::Assets => Some((0x00A2_0000, 0x005E_0000)), // 5.875 MB
            BackupScope::Running => None, // Determined dynamically from device info
        }
    }
}

/// Metadata returned when initiating a firmware backup transfer.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct BackupMetadata {
    pub scope: String,
    pub total_bytes: u64,
    pub chunk_size: usize,
    pub sha256: Option<String>,
    pub firmware_version: Option<String>,
}

/// A parsed firmware log line.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct LogLine {
    pub level: Option<char>,
    pub timestamp_ms: Option<u64>,
    pub tag: Option<String>,
    pub message: String,
    pub raw: String,
}

/// Device Wi-Fi operating mode matching `Note4WifiMode` in `firmware/components/note4_config/include/note4_config.h`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize, clap::ValueEnum)]
#[serde(rename_all = "snake_case")]
pub enum WifiMode {
    /// 按需省电（同步后断开）
    #[value(name = "on-demand", alias = "on_demand")]
    OnDemand,
    /// 常连模式（保持在线）
    #[value(name = "always-on", alias = "always_on")]
    AlwaysOn,
    /// 离线模式（不自动联网）
    Offline,
}

impl std::fmt::Display for WifiMode {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            WifiMode::OnDemand => write!(f, "按需省电 (on-demand)"),
            WifiMode::AlwaysOn => write!(f, "常连模式 (always-on)"),
            WifiMode::Offline => write!(f, "离线模式 (offline)"),
        }
    }
}

/// Request payload to configure device Wi-Fi credentials and behavior.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct WifiConfigRequest {
    pub ssid: String,
    pub password: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub mode: Option<WifiMode>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub refresh_interval_min: Option<u16>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub standby_network: Option<bool>,
    pub connect_now: bool,
}

/// Device Wi-Fi configuration & live connection status.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct WifiConfigStatus {
    pub configured: bool,
    pub ssid: String,
    pub mode: WifiMode,
    pub refresh_interval_min: u16,
    pub standby_network: bool,
    pub connected: bool,
    pub ip: Option<String>,
    pub rssi: Option<i8>,
    pub channel: Option<u8>,
    pub message: Option<String>,
}

/// Nearby Wi-Fi AP entry returned by device-side Wi-Fi scan.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct WifiApInfo {
    pub ssid: String,
    pub bssid: Option<String>,
    pub rssi: i8,
    pub channel: u8,
    pub auth_mode: String,
}

/// Weather location configuration matching `Note4Config` (`location_name[48]`, `latitude`, `longitude`).
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct LocationConfig {
    pub name: String,
    pub latitude: f64,
    pub longitude: f64,
}

/// Request payload to update device weather location.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct LocationSetRequest {
    pub name: String,
    pub latitude: f64,
    pub longitude: f64,
    pub refresh_now: bool,
}

/// Immediate network sync scope for `code-buddy refresh`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize, clap::ValueEnum)]
#[serde(rename_all = "lowercase")]
pub enum RefreshTarget {
    /// 同步全部（校时 + 天气 + 谨言 + 全部已安装桌面插件数据源）
    All,
    /// 仅同步时间（SNTP / HTTPS Date -> PCF8563 RTC）
    Time,
    /// 仅刷新天气与空气质量
    Weather,
    /// 仅刷新所有桌面插件数据源
    Plugins,
}

impl RefreshTarget {
    pub fn as_str(&self) -> &'static str {
        match self {
            RefreshTarget::All => "all",
            RefreshTarget::Time => "time",
            RefreshTarget::Weather => "weather",
            RefreshTarget::Plugins => "plugins",
        }
    }
}

/// Report returned by `network.refresh` / `POST /api/v1/network/refresh`.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct RefreshResult {
    pub status: String,
    pub target: String,
    pub duration_ms: u64,
    #[serde(default)]
    pub synced_providers: Vec<String>,
    pub time_synced: bool,
    pub local_time: Option<String>,
    pub weather_summary: Option<String>,
    pub screen_refreshed: bool,
    pub message: Option<String>,
}

/// Request payload for `weather.config.set` / `POST /api/v1/weather/config` (QWeather JWT).
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct WeatherConfigRequest {
    pub api_host: String,
    pub developer_id: String,
    pub project_id: String,
    pub key_id: String,
    pub private_key_hex: String,
    pub sync_now: bool,
}

/// Status returned by `weather.config.get` / `weather.config.set` / `weather.config.clear`.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct WeatherConfigStatus {
    pub provider: String,
    #[serde(default)]
    pub auth_mode: Option<String>,
    pub activated: bool,
    pub api_host: Option<String>,
    #[serde(default)]
    pub developer_id: Option<String>,
    pub project_id: Option<String>,
    pub key_id: Option<String>,
    pub has_private_key: bool,
    pub public_key_fingerprint: Option<String>,
    pub message: Option<String>,
}

/// Power control action (`reboot` or `shutdown`).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum PowerAction {
    Reboot,
    Shutdown,
}

impl PowerAction {
    pub fn as_str(&self) -> &'static str {
        match self {
            PowerAction::Reboot => "reboot",
            PowerAction::Shutdown => "shutdown",
        }
    }
}

/// Acknowledgement returned before the ESP32-S3 reboots or cuts battery latch.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct PowerAck {
    pub accepted: bool,
    pub action: String,
    pub delay_ms: u32,
}

/// Validate Wi-Fi credentials against `Note4Config` NVS field sizes (`wifi_ssid[33]`, `wifi_password[65]`).
pub fn validate_wifi_config(req: &WifiConfigRequest) -> Result<()> {
    if req.ssid.is_empty() {
        return Err(CliError::Config("Wi-Fi SSID 不能为空".into()));
    }
    if req.ssid.len() > 32 {
        return Err(CliError::Config(format!(
            "Wi-Fi SSID 超过 32 字节上限（当前 {} 字节）",
            req.ssid.len()
        )));
    }
    if req.password.len() > 64 {
        return Err(CliError::Config(format!(
            "Wi-Fi 密码超过 64 字节上限（当前 {} 字节）",
            req.password.len()
        )));
    }
    if let Some(interval) = req.refresh_interval_min {
        if interval < 5 {
            return Err(CliError::Config(
                "网络同步间隔不能小于 5 分钟（固件最低限制 5 分钟）".into(),
            ));
        }
    }
    Ok(())
}

/// Validate weather location fields against `Note4Config` (`location_name[48]`, WGS84 lat/lon bounds).
pub fn validate_location_config(name: &str, lat: f64, lon: f64) -> Result<()> {
    let trimmed = name.trim();
    if trimmed.is_empty() {
        return Err(CliError::Config("地点名称不能为空".into()));
    }
    if trimmed.len() > 47 {
        return Err(CliError::Config(format!(
            "地点名称超过固件 47 字节限制（当前 {} 字节）",
            trimmed.len()
        )));
    }
    if !lat.is_finite() || !(-90.0..=90.0).contains(&lat) {
        return Err(CliError::Config(format!(
            "纬度无效: {lat}（需在 -90.0 ~ 90.0 之间）"
        )));
    }
    if !lon.is_finite() || !(-180.0..=180.0).contains(&lon) {
        return Err(CliError::Config(format!(
            "经度无效: {lon}（需在 -180.0 ~ 180.0 之间）"
        )));
    }
    Ok(())
}

impl LogLine {
    /// Parse an ESP-IDF formatted log line such as:
    /// `I (12345) note4_app: OK pressed: manual sync & refresh`
    pub fn parse_espidf(raw_line: &str) -> Self {
        let cleaned = crate::ui::strip_ansi(raw_line);
        let trimmed = cleaned.trim_end_matches(&['\r', '\n'][..]);
        let bytes = trimmed.as_bytes();

        if bytes.len() >= 5
            && matches!(bytes[0], b'E' | b'W' | b'I' | b'D' | b'V')
            && bytes[1] == b' '
            && bytes[2] == b'('
        {
            if let Some(close_paren) = trimmed[3..].find(')') {
                let ts_str = &trimmed[3..3 + close_paren];
                let rest = trimmed[3 + close_paren + 1..].trim_start();
                if let Some(colon) = rest.find(':') {
                    let tag = rest[..colon].trim().to_string();
                    let msg = rest[colon + 1..].trim_start().to_string();
                    return Self {
                        level: Some(bytes[0] as char),
                        timestamp_ms: ts_str.parse::<u64>().ok(),
                        tag: Some(tag),
                        message: msg,
                        raw: trimmed.to_string(),
                    };
                }
            }
        }

        Self {
            level: None,
            timestamp_ms: None,
            tag: None,
            message: trimmed.to_string(),
            raw: trimmed.to_string(),
        }
    }
}

/// Validate UTF-8 text strictly matching firmware's `Note4TextStream::IsValidUtf8Text`.
/// Allows printable ASCII (0x20..=0x7E), `\t`, `\n`, `\r`, and valid multi-byte UTF-8.
/// Rejects NUL, DEL, and binary control characters.
pub fn validate_firmware_utf8_text(text: &str) -> Result<()> {
    if text.is_empty() {
        return Err(CliError::InvalidTextStream("empty payload".into()));
    }
    for (idx, b) in text.bytes().enumerate() {
        if b < 0x80 {
            let allowed = b == b'\t' || b == b'\n' || b == b'\r' || (0x20..=0x7E).contains(&b);
            if !allowed {
                return Err(CliError::InvalidTextStream(format!(
                    "disallowed control byte 0x{b:02X} at offset {idx}"
                )));
            }
        }
    }
    Ok(())
}

/// Sanitize arbitrary UTF-8 log/stream text so firmware accepts it cleanly:
/// optionally strips ANSI escape codes and replaces disallowed control bytes.
pub fn sanitize_for_firmware_stream(input: &str, strip_ansi: bool) -> String {
    let base = if strip_ansi {
        crate::ui::strip_ansi(input)
    } else {
        input.to_string()
    };

    let mut out = String::with_capacity(base.len());
    for ch in base.chars() {
        if ch.is_ascii() {
            let b = ch as u8;
            if b == b'\t' || b == b'\n' || b == b'\r' || (0x20..=0x7E).contains(&b) {
                out.push(ch);
            }
        } else {
            out.push(ch);
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn usb_frame_roundtrip_and_log_passthrough() {
        let req = RpcRequest {
            id: 42,
            method: "system.info".into(),
            params: serde_json::json!({}),
        };
        let encoded = encode_usb_frame(&req).unwrap();
        assert!(encoded.starts_with(USB_RPC_PREFIX));
        assert!(encoded.ends_with('\n'));

        let log_line = "I (1200) note4_app: Booting Zectrix Note 4\n";
        assert!(try_decode_usb_frame(log_line).unwrap().is_none());

        let resp_line = format!(
            "{USB_RPC_PREFIX}{{\"id\":42,\"ok\":true,\"result\":{{\"pong\":true}}}}\n"
        );
        let decoded = try_decode_usb_frame(&resp_line).unwrap().unwrap();
        assert_eq!(decoded.id, 42);
        assert!(decoded.ok);
    }

    #[test]
    fn ble_frame_chunking_and_reassembly() {
        let payload = b"hello code-buddy ble rpc payload across multiple chunks 1234567890!";
        let frames = encode_ble_frames(payload, 20);
        assert!(frames.len() >= 3);

        let mut reassembler = BleFrameReassembler::default();
        let mut out = None;
        for f in frames {
            out = reassembler.push(&f).unwrap();
        }
        assert_eq!(out.unwrap(), payload);
    }

    #[test]
    fn espidf_log_parser() {
        let line = LogLine::parse_espidf("\x1b[0;32mI (4821) note4_app: Wi-Fi connected\x1b[0m\r\n");
        assert_eq!(line.level, Some('I'));
        assert_eq!(line.timestamp_ms, Some(4821));
        assert_eq!(line.tag.as_deref(), Some("note4_app"));
        assert_eq!(line.message, "Wi-Fi connected");
    }

    #[test]
    fn firmware_utf8_validation_matches_cpp() {
        assert!(validate_firmware_utf8_text("Hello 中文 123\t\n").is_ok());
        assert!(validate_firmware_utf8_text("bad\x00null").is_err());
        assert!(validate_firmware_utf8_text("\x1b[31mred\x1b[0m").is_err());
        let clean = sanitize_for_firmware_stream("\x1b[31mERROR\x1b[0m: fail\x07\n", true);
        assert_eq!(clean, "ERROR: fail\n");
        assert!(validate_firmware_utf8_text(&clean).is_ok());
    }

    #[test]
    fn wifi_and_location_validators_match_firmware_nvs_limits() {
        let valid_wifi = WifiConfigRequest {
            ssid: "MyOfficeWiFi".into(),
            password: "secret-password".into(),
            mode: Some(WifiMode::AlwaysOn),
            refresh_interval_min: Some(15),
            standby_network: Some(false),
            connect_now: true,
        };
        assert!(validate_wifi_config(&valid_wifi).is_ok());

        let too_long_ssid = WifiConfigRequest {
            ssid: "a".repeat(33),
            ..valid_wifi.clone()
        };
        assert!(validate_wifi_config(&too_long_ssid).is_err());

        let bad_interval = WifiConfigRequest {
            refresh_interval_min: Some(2),
            ..valid_wifi
        };
        assert!(validate_wifi_config(&bad_interval).is_err());

        assert!(validate_location_config("广州越秀", 23.1291, 113.2644).is_ok());
        assert!(validate_location_config("", 23.1291, 113.2644).is_err());
        assert!(validate_location_config("广州", 95.0, 113.2644).is_err());
        assert!(validate_location_config("广州", 23.1291, 185.0).is_err());
    }
}
