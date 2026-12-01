use std::fs;
use std::path::PathBuf;

use serde::{Deserialize, Serialize};

use crate::error::{CliError, Result};
use crate::protocol::{TransportKind, DEFAULT_USB_BAUD, DEFAULT_WIFI_PORT};

/// Persisted CLI connection configuration (`~/.config/code-buddy/config.toml`).
#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct CliConfig {
    pub active: Option<ConnectionProfile>,
}

/// Active device connection profile saved by `code-buddy connect`.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ConnectionProfile {
    pub transport: TransportKind,
    /// USB serial port path (e.g. `/dev/cu.usbmodem1101` or `COM3`).
    pub usb_port: Option<String>,
    pub usb_baud: Option<u32>,
    /// Wi-Fi host or IP (e.g. `192.168.1.42` or `code-buddy.local`).
    pub wifi_host: Option<String>,
    pub wifi_port: Option<u16>,
    pub wifi_token: Option<String>,
    /// BLE device name or peripheral address/UUID.
    pub ble_device: Option<String>,
    /// Cached human-friendly device label from last handshake.
    pub device_name: Option<String>,
    pub device_mac: Option<String>,
    pub connected_at: Option<String>,
}

impl ConnectionProfile {
    pub fn usb(port: String, baud: Option<u32>) -> Self {
        Self {
            transport: TransportKind::Usb,
            usb_port: Some(port),
            usb_baud: Some(baud.unwrap_or(DEFAULT_USB_BAUD)),
            wifi_host: None,
            wifi_port: None,
            wifi_token: None,
            ble_device: None,
            device_name: None,
            device_mac: None,
            connected_at: None,
        }
    }

    pub fn wifi(host: String, port: Option<u16>, token: Option<String>) -> Self {
        Self {
            transport: TransportKind::Wifi,
            usb_port: None,
            usb_baud: None,
            wifi_host: Some(host),
            wifi_port: Some(port.unwrap_or(DEFAULT_WIFI_PORT)),
            wifi_token: token,
            ble_device: None,
            device_name: None,
            device_mac: None,
            connected_at: None,
        }
    }

    pub fn ble(device: Option<String>) -> Self {
        Self {
            transport: TransportKind::Ble,
            usb_port: None,
            usb_baud: None,
            wifi_host: None,
            wifi_port: None,
            wifi_token: None,
            ble_device: device,
            device_name: None,
            device_mac: None,
            connected_at: None,
        }
    }

    pub fn summary(&self) -> String {
        match self.transport {
            TransportKind::Usb => format!(
                "USB ({} @ {} baud)",
                self.usb_port.as_deref().unwrap_or("auto"),
                self.usb_baud.unwrap_or(DEFAULT_USB_BAUD)
            ),
            TransportKind::Wifi => format!(
                "Wi-Fi ({}:{})",
                self.wifi_host.as_deref().unwrap_or("unknown"),
                self.wifi_port.unwrap_or(DEFAULT_WIFI_PORT)
            ),
            TransportKind::Ble => format!(
                "BLE ({})",
                self.ble_device.as_deref().unwrap_or("auto")
            ),
        }
    }
}

/// Parse `host` or `host:port` (or `http://host:port`) cleanly into `(host, Option<port>)`.
pub fn parse_host_port(input: &str) -> (String, Option<u16>) {
    let stripped = input
        .trim()
        .strip_prefix("http://")
        .or_else(|| input.trim().strip_prefix("https://"))
        .unwrap_or(input.trim())
        .trim_end_matches('/');

    if let Some((h, p)) = stripped.rsplit_once(':') {
        if let Ok(port) = p.parse::<u16>() {
            return (h.to_string(), Some(port));
        }
    }
    (stripped.to_string(), None)
}

impl CliConfig {
    pub fn config_path() -> Result<PathBuf> {
        if let Ok(custom) = std::env::var("CODE_BUDDY_CONFIG") {
            return Ok(PathBuf::from(custom));
        }
        let base = dirs::config_dir()
            .ok_or_else(|| CliError::Config("无法定位系统配置目录".into()))?;
        Ok(base.join("code-buddy").join("config.toml"))
    }

    pub fn load() -> Result<Self> {
        let path = Self::config_path()?;
        if !path.exists() {
            return Ok(Self::default());
        }
        let raw = fs::read_to_string(&path)?;
        toml::from_str(&raw).map_err(|e| CliError::Config(format!("解析配置失败: {e}")))
    }

    pub fn save(&self) -> Result<PathBuf> {
        let path = Self::config_path()?;
        if let Some(parent) = path.parent() {
            fs::create_dir_all(parent)?;
        }
        let encoded =
            toml::to_string_pretty(self).map_err(|e| CliError::Config(e.to_string()))?;
        fs::write(&path, encoded)?;
        Ok(path)
    }

    pub fn clear_active(&mut self) -> Result<()> {
        self.active = None;
        self.save()?;
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parse_host_port_variants() {
        assert_eq!(parse_host_port("192.168.1.42"), ("192.168.1.42".into(), None));
        assert_eq!(
            parse_host_port("192.168.1.42:9000"),
            ("192.168.1.42".into(), Some(9000))
        );
        assert_eq!(
            parse_host_port("http://code-buddy.local:8080/"),
            ("code-buddy.local".into(), Some(8080))
        );
    }
}
