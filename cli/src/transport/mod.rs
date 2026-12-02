pub mod ble;
pub mod ble_daemon;
pub mod usb;
pub mod wifi;

use std::path::Path;
use std::sync::Arc;
use std::time::Duration;

use async_trait::async_trait;
use tokio::sync::mpsc;
use tokio_util::sync::CancellationToken;

use crate::config::ConnectionProfile;
use crate::error::Result;
use crate::n4p::DesktopImportPlan;
use crate::protocol::{
    BackupScope, DesktopImportResult, DesktopSlotInfo, DeviceInfo, LocationConfig,
    LocationSetRequest, LogLine, PowerAck, PowerAction, RefreshResult, RefreshTarget,
    TransportKind, WeatherConfigRequest, WeatherConfigStatus, WifiApInfo, WifiConfigRequest,
    WifiConfigStatus,
};

/// Callback invoked during long transfers: `(bytes_done, total_bytes_optional)`.
pub type ProgressCallback = Arc<dyn Fn(u64, Option<u64>) + Send + Sync>;

/// Result of a completed firmware backup transfer.
#[derive(Debug, Clone)]
pub struct BackupTransferResult {
    pub bytes_written: u64,
    pub sha256: String,
    pub verified_remote_hash: bool,
    pub method: String,
}

/// Unified asynchronous device transport implemented by USB, Wi-Fi, and BLE backends.
#[async_trait]
pub trait DeviceTransport: Send + Sync {
    fn kind(&self) -> TransportKind;
    fn endpoint_label(&self) -> String;

    async fn set_cli_connected(&self, connected: bool) -> Result<()>;

    async fn get_device_info(&self) -> Result<DeviceInfo>;

    async fn list_desktops(&self) -> Result<Vec<DesktopSlotInfo>>;

    async fn upload_desktop(
        &self,
        plan: DesktopImportPlan,
        pkg_bytes: &[u8],
        on_progress: Option<ProgressCallback>,
    ) -> Result<DesktopImportResult>;

    async fn remove_desktop(&self, slot_1based: usize) -> Result<()>;

    async fn push_desktop_data(&self, payload: &serde_json::Value) -> Result<serde_json::Value>;

    async fn backup_firmware(
        &self,
        scope: BackupScope,
        output_path: &Path,
        on_progress: Option<ProgressCallback>,
    ) -> Result<BackupTransferResult>;

    async fn stream_logs(
        &self,
        tail_lines: usize,
        tx: mpsc::Sender<LogLine>,
        cancel: CancellationToken,
    ) -> Result<()>;

    async fn push_text_stream(&self, source_label: &str, text: &str) -> Result<()>;

    async fn clear_text_stream(&self) -> Result<()>;

    async fn power_control(&self, action: PowerAction, delay_ms: u32) -> Result<PowerAck>;

    async fn set_wifi_config(&self, req: &WifiConfigRequest) -> Result<WifiConfigStatus>;

    async fn get_wifi_config(&self) -> Result<WifiConfigStatus>;

    async fn scan_device_wifi(&self) -> Result<Vec<WifiApInfo>>;

    async fn clear_wifi_config(&self) -> Result<()>;

    async fn set_location(&self, req: &LocationSetRequest) -> Result<LocationConfig>;

    async fn get_location(&self) -> Result<LocationConfig>;

    async fn set_weather_config(&self, req: &WeatherConfigRequest) -> Result<WeatherConfigStatus>;

    async fn get_weather_config(&self) -> Result<WeatherConfigStatus>;

    async fn clear_weather_config(&self) -> Result<WeatherConfigStatus>;

    async fn refresh_network(
        &self,
        target: RefreshTarget,
        render_screen: bool,
    ) -> Result<RefreshResult>;
}

/// Instantiate and connect a transport backend from a `ConnectionProfile`.
pub async fn open_transport(
    profile: &ConnectionProfile,
    timeout: Duration,
) -> Result<Box<dyn DeviceTransport>> {
    match profile.transport {
        TransportKind::Usb => {
            let port = match &profile.usb_port {
                Some(p) => p.clone(),
                None => usb::auto_detect_usb_port()?,
            };
            let baud = profile.usb_baud.unwrap_or(crate::protocol::DEFAULT_USB_BAUD);
            Ok(Box::new(usb::UsbTransport::new(port, baud, timeout)))
        }
        TransportKind::Wifi => {
            let host = profile
                .wifi_host
                .clone()
                .ok_or_else(|| crate::error::CliError::Config("缺少 Wi-Fi 目标地址 (--host)".into()))?;
            let port = profile
                .wifi_port
                .unwrap_or(crate::protocol::DEFAULT_WIFI_PORT);
            let client = wifi::WifiTransport::new(host, port, profile.wifi_token.clone(), timeout)?;
            Ok(Box::new(client))
        }
        TransportKind::Ble => {
            let client = ble::BleTransport::connect(profile.ble_device.clone(), timeout).await?;
            Ok(Box::new(client))
        }
    }
}
