pub mod agent;
pub mod backup;
pub mod connect;
pub mod desktop;
pub mod info;
pub mod location;
pub mod logs;
pub mod power;
pub mod refresh;
pub mod stream;
pub mod version;
pub mod weather;
pub mod wifi;

use std::time::Duration;

use crate::cli::GlobalArgs;
use crate::config::{parse_host_port, CliConfig, ConnectionProfile};
use crate::error::{CliError, Result};
use crate::protocol::TransportKind;
use crate::transport::{open_transport, DeviceTransport};

/// Resolve the effective connection profile from CLI override flags or saved `~/.config/code-buddy/config.toml`.
pub fn resolve_profile(global: &GlobalArgs) -> Result<ConnectionProfile> {
    // 1. Explicit transport override via flags
    if let Some(kind) = global.transport {
        return match kind {
            TransportKind::Usb => Ok(ConnectionProfile::usb(
                global.port.clone().unwrap_or_default(),
                Some(global.baud),
            ))
            .map(|mut p| {
                if p.usb_port.as_deref() == Some("") {
                    p.usb_port = None;
                }
                p
            }),
            TransportKind::Wifi => {
                let raw_host = global.host.clone().ok_or_else(|| {
                    CliError::Config("使用 `--transport wifi` 时必须指定 `--host <IP[:PORT]>`".into())
                })?;
                let (h, port) = parse_host_port(&raw_host);
                Ok(ConnectionProfile::wifi(h, port, global.token.clone()))
            }
            TransportKind::Ble => Ok(ConnectionProfile::ble(global.ble_device.clone())),
        };
    }

    // 2. Implicit override if user passed --host / --port / --ble-device directly without --transport
    if let Some(raw_host) = &global.host {
        let (h, port) = parse_host_port(raw_host);
        return Ok(ConnectionProfile::wifi(h, port, global.token.clone()));
    }
    if let Some(port) = &global.port {
        return Ok(ConnectionProfile::usb(port.clone(), Some(global.baud)));
    }
    if let Some(dev) = &global.ble_device {
        return Ok(ConnectionProfile::ble(Some(dev.clone())));
    }

    // 3. Fall back to persisted active profile from `code-buddy connect`
    let cfg = CliConfig::load()?;
    cfg.active.ok_or(CliError::NotConnected)
}

/// Resolve profile and open an active `DeviceTransport`.
pub async fn connect_active_transport(global: &GlobalArgs) -> Result<(ConnectionProfile, Box<dyn DeviceTransport>)> {
    connect_active_transport_min_timeout(global, 1).await
}

/// Resolve profile and open an active `DeviceTransport` with at least `min_timeout_secs`.
pub async fn connect_active_transport_min_timeout(
    global: &GlobalArgs,
    min_timeout_secs: u64,
) -> Result<(ConnectionProfile, Box<dyn DeviceTransport>)> {
    let profile = resolve_profile(global)?;
    let timeout = Duration::from_secs(global.timeout.max(min_timeout_secs).max(1));
    let transport = open_transport(&profile, timeout).await?;
    Ok((profile, transport))
}
