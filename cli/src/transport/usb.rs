use std::fs::File;
use std::io::{BufRead, BufReader, Write};
use std::path::Path;
use std::process::Command;
use std::sync::atomic::{AtomicU64, Ordering};
use std::time::{Duration, Instant};

use async_trait::async_trait;
use base64::Engine;
use serde_json::{json, Value};
use serialport::SerialPortType;
use sha2::{Digest, Sha256};
use tokio::sync::mpsc;
use tokio_util::sync::CancellationToken;

use crate::error::{CliError, Result};
use crate::n4p::DesktopImportPlan;
use crate::protocol::{
    encode_usb_frame, try_decode_usb_frame, BackupMetadata, BackupScope, DesktopImportResult,
    DesktopSlotInfo, DeviceInfo, DiscoveredDevice, LocationConfig, LocationSetRequest, LogLine,
    PowerAck, PowerAction, RefreshResult, RefreshTarget, RpcRequest, TransportKind,
    WeatherConfigRequest, WeatherConfigStatus, WifiApInfo, WifiConfigRequest, WifiConfigStatus,
    ESP32S3_USB_PID, ESP32S3_USB_VID,
};
use crate::transport::{BackupTransferResult, DeviceTransport, ProgressCallback};

/// Scan available serial ports and highlight ESP32-S3 native USB-Serial/JTAG devices.
pub fn scan_usb_devices() -> Result<Vec<DiscoveredDevice>> {
    let ports = serialport::available_ports().map_err(|e| CliError::Transport {
        transport: "usb",
        message: format!("枚举串口失败: {e}"),
    })?;

    let mut devices = Vec::new();
    for p in ports {
        // On macOS prefer `/dev/cu.*` over `/dev/tty.*` for outgoing serial connections.
        #[cfg(target_os = "macos")]
        if p.port_name.starts_with("/dev/tty.") {
            continue;
        }

        match &p.port_type {
            SerialPortType::UsbPort(info) => {
                let is_esp32s3 = info.vid == ESP32S3_USB_VID && info.pid == ESP32S3_USB_PID;
                let product = info
                    .product
                    .clone()
                    .unwrap_or_else(|| "USB Serial Device".to_string());
                let mfg = info.manufacturer.clone().unwrap_or_default();
                let serial = info
                    .serial_number
                    .as_deref()
                    .map(|s| format!(", SN={s}"))
                    .unwrap_or_default();
                let details = format!(
                    "VID:0x{:04X} PID:0x{:04X}{}{}",
                    info.vid,
                    info.pid,
                    if mfg.is_empty() {
                        String::new()
                    } else {
                        format!(" ({mfg})")
                    },
                    serial
                );
                devices.push(DiscoveredDevice {
                    transport: TransportKind::Usb,
                    name: if is_esp32s3 {
                        format!("code-buddy / ESP32-S3 ({product})")
                    } else {
                        product
                    },
                    address: p.port_name,
                    details,
                    rssi: None,
                    recommended: is_esp32s3,
                });
            }
            _ => {
                // Include non-USB serial ports only if they look like standard USB-UART names.
                if p.port_name.contains("usb")
                    || p.port_name.contains("ACM")
                    || p.port_name.contains("COM")
                {
                    devices.push(DiscoveredDevice {
                        transport: TransportKind::Usb,
                        name: "Serial Port".into(),
                        address: p.port_name,
                        details: format!("{:?}", p.port_type),
                        rssi: None,
                        recommended: false,
                    });
                }
            }
        }
    }

    // Put ESP32-S3 recommended ports first.
    devices.sort_by_key(|d| (!d.recommended, d.address.clone()));
    Ok(devices)
}

/// Automatically select the ESP32-S3 USB port if exactly one matching device is plugged in.
pub fn auto_detect_usb_port() -> Result<String> {
    let devices = scan_usb_devices()?;
    let recommended: Vec<&DiscoveredDevice> = devices.iter().filter(|d| d.recommended).collect();
    if recommended.len() == 1 {
        return Ok(recommended[0].address.clone());
    }
    if recommended.len() > 1 {
        let list = recommended
            .iter()
            .map(|d| d.address.as_str())
            .collect::<Vec<_>>()
            .join(", ");
        return Err(CliError::Transport {
            transport: "usb",
            message: format!("发现多个 ESP32-S3 设备 ({list})，请使用 `--port <串口>` 指定目标设备"),
        });
    }
    if devices.len() == 1 {
        return Ok(devices[0].address.clone());
    }
    Err(CliError::Transport {
        transport: "usb",
        message: "未检测到 ESP32-S3 USB 设备 (VID 0x303A / PID 0x1001)，请确认已通过数据线连接或使用 `--port` 手动指定".into(),
    })
}

/// USB-Serial/JTAG transport using framed JSON-RPC (`@CB1:{...}\n`) multiplexed with raw ESP-IDF logs.
pub struct UsbTransport {
    port_name: String,
    baud: u32,
    timeout: Duration,
    next_id: AtomicU64,
}

impl UsbTransport {
    pub fn new(port_name: String, baud: u32, timeout: Duration) -> Self {
        Self {
            port_name,
            baud,
            timeout,
            next_id: AtomicU64::new(1),
        }
    }

    pub fn port_name(&self) -> &str {
        &self.port_name
    }

    fn rpc_call_blocking(&self, method: &str, params: Value) -> Result<Value> {
        let id = self.next_id.fetch_add(1, Ordering::Relaxed);
        let req = RpcRequest {
            id,
            method: method.to_string(),
            params,
        };
        let frame = encode_usb_frame(&req)?;

        let mut port = serialport::new(&self.port_name, self.baud)
            .timeout(Duration::from_millis(200))
            .open()
            .map_err(|e| CliError::Transport {
                transport: "usb",
                message: format!("无法打开串口 {}: {e}", self.port_name),
            })?;

        let _ = port.clear(serialport::ClearBuffer::Input);
        port.write_all(frame.as_bytes()).map_err(|e| CliError::Transport {
            transport: "usb",
            message: format!("串口写入失败: {e}"),
        })?;
        port.flush().map_err(|e| CliError::Transport {
            transport: "usb",
            message: format!("串口刷新失败: {e}"),
        })?;

        let deadline = Instant::now() + self.timeout;
        let mut reader = BufReader::new(port);
        let mut line = String::new();

        while Instant::now() < deadline {
            line.clear();
            match reader.read_line(&mut line) {
                Ok(0) => continue,
                Ok(_) => {
                    if let Ok(Some(resp)) = try_decode_usb_frame(&line) {
                        if resp.id == id {
                            return resp.into_result();
                        }
                    }
                }
                Err(e) if e.kind() == std::io::ErrorKind::TimedOut => continue,
                Err(e) => {
                    return Err(CliError::Transport {
                        transport: "usb",
                        message: format!("串口读取失败: {e}"),
                    });
                }
            }
        }

        Err(CliError::Timeout(format!(
            "USB RPC `{method}` 在 {:.1}s 内未收到固件响应（请确认设备已刷写支持 CLI 协议的固件）",
            self.timeout.as_secs_f64()
        )))
    }

    async fn rpc_call(&self, method: &str, params: Value) -> Result<Value> {
        self.rpc_call_with_timeout(method, params, self.timeout).await
    }

    async fn rpc_call_with_timeout(
        &self,
        method: &str,
        params: Value,
        timeout: Duration,
    ) -> Result<Value> {
        let port_name = self.port_name.clone();
        let baud = self.baud;
        let id = self.next_id.fetch_add(1, Ordering::Relaxed);
        let method_owned = method.to_string();

        tokio::task::spawn_blocking(move || {
            let helper = UsbTransport {
                port_name,
                baud,
                timeout,
                next_id: AtomicU64::new(id),
            };
            helper.rpc_call_blocking(&method_owned, params)
        })
        .await
        .map_err(|e| CliError::Transport {
            transport: "usb",
            message: format!("USB 后台任务异常: {e}"),
        })?
    }

    /// Perform a low-level SPI Flash backup via `esptool` / `esptool.py` (supports full 16MB flash dump).
    pub fn backup_via_esptool(
        port_name: &str,
        scope: BackupScope,
        output_path: &Path,
        baud: u32,
    ) -> Result<BackupTransferResult> {
        let (offset, size) = scope.flash_region().ok_or_else(|| {
            CliError::Config(
                "`esptool` 模式需要明确分区范围（如 full / ota0 / ota1 / assets / nvs）".into(),
            )
        })?;

        let esptool_bin = find_esptool_binary().ok_or_else(|| {
            CliError::ExternalTool(
                "未找到 `esptool.py` 或 `esptool`（可通过 `pip install esptool` 或激活 `source env.sh` 安装）"
                    .into(),
            )
        })?;

        if let Some(parent) = output_path.parent() {
            if !parent.as_os_str().is_empty() {
                std::fs::create_dir_all(parent)?;
            }
        }

        let status = Command::new(&esptool_bin)
            .args([
                "--chip",
                "esp32s3",
                "--port",
                port_name,
                "--baud",
                &baud.to_string(),
                "read_flash",
                &format!("0x{offset:X}"),
                &format!("0x{size:X}"),
                &output_path.to_string_lossy(),
            ])
            .status()
            .map_err(|e| CliError::ExternalTool(format!("执行 {esptool_bin} 失败: {e}")))?;

        if !status.success() {
            return Err(CliError::ExternalTool(format!(
                "{esptool_bin} 备份失败，退出码: {:?}",
                status.code()
            )));
        }

        let (bytes_written, sha256) = hash_file_sha256(output_path)?;
        Ok(BackupTransferResult {
            bytes_written,
            sha256,
            verified_remote_hash: false,
            method: format!("esptool ({esptool_bin})"),
        })
    }
}

pub fn find_esptool_binary() -> Option<String> {
    for candidate in ["esptool.py", "esptool"] {
        if Command::new(candidate)
            .arg("version")
            .output()
            .map(|o| o.status.success())
            .unwrap_or(false)
        {
            return Some(candidate.to_string());
        }
    }
    None
}

pub fn hash_file_sha256(path: &Path) -> Result<(u64, String)> {
    let mut file = File::open(path)?;
    let mut hasher = Sha256::new();
    let mut buf = [0u8; 64 * 1024];
    let mut total = 0u64;
    loop {
        let n = std::io::Read::read(&mut file, &mut buf)?;
        if n == 0 {
            break;
        }
        hasher.update(&buf[..n]);
        total += n as u64;
    }
    Ok((total, hex::encode(hasher.finalize())))
}

#[async_trait]
impl DeviceTransport for UsbTransport {
    fn kind(&self) -> TransportKind {
        TransportKind::Usb
    }

    fn endpoint_label(&self) -> String {
        format!("usb://{}@{}", self.port_name, self.baud)
    }

    async fn set_cli_connected(&self, connected: bool) -> Result<()> {
        self.rpc_call("session.set", json!({ "connected": connected }))
            .await?;
        Ok(())
    }

    async fn get_device_info(&self) -> Result<DeviceInfo> {
        let val = self.rpc_call("system.info", json!({})).await?;
        serde_json::from_value(val).map_err(|e| CliError::Protocol(format!("system.info 字段解析失败: {e}")))
    }

    async fn list_desktops(&self) -> Result<Vec<DesktopSlotInfo>> {
        let val = self.rpc_call("desktop.list", json!({})).await?;
        let slots_val = val.get("slots").cloned().unwrap_or(val);
        serde_json::from_value(slots_val)
            .map_err(|e| CliError::Protocol(format!("desktop.list 解析失败: {e}")))
    }

    async fn upload_desktop(
        &self,
        plan: DesktopImportPlan,
        pkg_bytes: &[u8],
        on_progress: Option<ProgressCallback>,
    ) -> Result<DesktopImportResult> {
        let crc32 = crc32fast::hash(pkg_bytes);
        let begin = self
            .rpc_call(
                "desktop.upload.begin",
                json!({
                    "slot": plan.slot_1based(),
                    "mode": if plan.is_replace() { "replace" } else { "append" },
                    "size": pkg_bytes.len(),
                    "crc32": crc32,
                }),
            )
            .await?;
        let transfer_id = begin
            .get("transfer_id")
            .and_then(|v| v.as_str())
            .unwrap_or("default")
            .to_string();
        let chunk_size = begin
            .get("chunk_size")
            .and_then(|v| v.as_u64())
            .unwrap_or(1024) as usize;

        let total = pkg_bytes.len() as u64;
        let mut sent = 0usize;
        let b64 = base64::engine::general_purpose::STANDARD;

        while sent < pkg_bytes.len() {
            let end = (sent + chunk_size).min(pkg_bytes.len());
            let chunk = &pkg_bytes[sent..end];
            self.rpc_call(
                "desktop.upload.chunk",
                json!({
                    "transfer_id": transfer_id,
                    "offset": sent,
                    "data_b64": b64.encode(chunk),
                }),
            )
            .await?;
            sent = end;
            if let Some(cb) = &on_progress {
                cb(sent as u64, Some(total));
            }
        }

        let committed = self
            .rpc_call(
                "desktop.upload.commit",
                json!({
                    "transfer_id": transfer_id,
                    "slot": plan.slot_1based(),
                    "mode": if plan.is_replace() { "replace" } else { "append" },
                    "crc32": crc32,
                }),
            )
            .await?;

        serde_json::from_value(committed)
            .map_err(|e| CliError::Protocol(format!("desktop.upload.commit 解析失败: {e}")))
    }

    async fn remove_desktop(&self, slot_1based: usize) -> Result<()> {
        self.rpc_call("desktop.remove", json!({ "slot": slot_1based }))
            .await?;
        Ok(())
    }

    async fn push_desktop_data(&self, payload: &serde_json::Value) -> Result<serde_json::Value> {
        self.rpc_call("desktop.push_data", payload.clone()).await
    }

    async fn backup_firmware(
        &self,
        scope: BackupScope,
        output_path: &Path,
        on_progress: Option<ProgressCallback>,
    ) -> Result<BackupTransferResult> {
        let meta_val = self
            .rpc_call("firmware.backup.begin", json!({ "scope": scope.as_str() }))
            .await?;
        let meta: BackupMetadata = serde_json::from_value(meta_val)
            .map_err(|e| CliError::Protocol(format!("firmware.backup.begin 解析失败: {e}")))?;

        if let Some(parent) = output_path.parent() {
            if !parent.as_os_str().is_empty() {
                std::fs::create_dir_all(parent)?;
            }
        }
        let mut out_file = File::create(output_path)?;
        let mut hasher = Sha256::new();
        let mut offset = 0u64;
        let chunk_size = meta.chunk_size.max(512) as u64;
        let b64 = base64::engine::general_purpose::STANDARD;

        while offset < meta.total_bytes {
            let req_len = chunk_size.min(meta.total_bytes - offset);
            let chunk_val = self
                .rpc_call(
                    "firmware.backup.chunk",
                    json!({
                        "scope": scope.as_str(),
                        "offset": offset,
                        "length": req_len,
                    }),
                )
                .await?;
            let data_b64 = chunk_val
                .get("data_b64")
                .and_then(|v| v.as_str())
                .ok_or_else(|| CliError::Protocol("backup chunk 缺少 data_b64".into()))?;
            let bytes = b64
                .decode(data_b64)
                .map_err(|e| CliError::Protocol(format!("base64 解码失败: {e}")))?;
            if bytes.is_empty() {
                break;
            }
            out_file.write_all(&bytes)?;
            hasher.update(&bytes);
            offset += bytes.len() as u64;
            if let Some(cb) = &on_progress {
                cb(offset, Some(meta.total_bytes));
            }
        }
        out_file.flush()?;

        let computed = hex::encode(hasher.finalize());
        let mut verified = false;
        if let Some(expected) = &meta.sha256 {
            if !expected.eq_ignore_ascii_case(&computed) {
                return Err(CliError::Protocol(format!(
                    "固件备份 SHA-256 校验失败: 期望 {expected}，实际 {computed}"
                )));
            }
            verified = true;
        }

        Ok(BackupTransferResult {
            bytes_written: offset,
            sha256: computed,
            verified_remote_hash: verified,
            method: "usb-rpc".into(),
        })
    }

    async fn stream_logs(
        &self,
        _tail_lines: usize,
        tx: mpsc::Sender<LogLine>,
        cancel: CancellationToken,
    ) -> Result<()> {
        let port_name = self.port_name.clone();
        let baud = self.baud;

        tokio::task::spawn_blocking(move || -> Result<()> {
            let mut reconnect_notified = false;
            while !cancel.is_cancelled() {
                let port = match serialport::new(&port_name, baud)
                    .timeout(Duration::from_millis(200))
                    .open()
                {
                    Ok(p) => {
                        reconnect_notified = false;
                        p
                    }
                    Err(e) => {
                        if !reconnect_notified {
                            let _ = tx.blocking_send(LogLine {
                                level: Some('W'),
                                timestamp_ms: None,
                                tag: Some("cli-usb".into()),
                                message: format!("等待串口 {port_name} 就绪 ({e})..."),
                                raw: format!("W (0) cli-usb: 等待串口 {port_name} 就绪 ({e})..."),
                            });
                            reconnect_notified = true;
                        }
                        std::thread::sleep(Duration::from_millis(600));
                        continue;
                    }
                };

                let mut reader = BufReader::new(port);
                let mut line = String::new();
                while !cancel.is_cancelled() {
                    line.clear();
                    match reader.read_line(&mut line) {
                        Ok(0) => continue,
                        Ok(_) => {
                            // Filter out multiplexed RPC frames so users only see real firmware logs.
                            if line.starts_with(crate::protocol::USB_RPC_PREFIX) {
                                continue;
                            }
                            let parsed = LogLine::parse_espidf(&line);
                            if tx.blocking_send(parsed).is_err() {
                                return Ok(());
                            }
                        }
                        Err(e) if e.kind() == std::io::ErrorKind::TimedOut => continue,
                        Err(_) => {
                            // Port dropped (e.g. device reset); loop back and auto-reconnect.
                            break;
                        }
                    }
                }
            }
            Ok(())
        })
        .await
        .map_err(|e| CliError::Transport {
            transport: "usb",
            message: format!("USB 日志线程异常: {e}"),
        })?
    }

    async fn push_text_stream(&self, source_label: &str, text: &str) -> Result<()> {
        self.rpc_call(
            "stream.push",
            json!({
                "source": source_label,
                "text": text,
            }),
        )
        .await?;
        Ok(())
    }

    async fn clear_text_stream(&self) -> Result<()> {
        self.rpc_call("stream.clear", json!({})).await?;
        Ok(())
    }

    async fn power_control(&self, action: PowerAction, delay_ms: u32) -> Result<PowerAck> {
        let method = match action {
            PowerAction::Reboot => "power.reboot",
            PowerAction::Shutdown => "power.shutdown",
        };
        let val = self.rpc_call(method, json!({ "delay_ms": delay_ms })).await?;
        serde_json::from_value(val)
            .map_err(|e| CliError::Protocol(format!("{method} 响应解析失败: {e}")))
    }

    async fn set_wifi_config(&self, req: &WifiConfigRequest) -> Result<WifiConfigStatus> {
        let params = serde_json::to_value(req).map_err(|e| CliError::Protocol(e.to_string()))?;
        let val = self.rpc_call("wifi.config.set", params).await?;
        serde_json::from_value(val)
            .map_err(|e| CliError::Protocol(format!("wifi.config.set 响应解析失败: {e}")))
    }

    async fn get_wifi_config(&self) -> Result<WifiConfigStatus> {
        let val = self.rpc_call("wifi.config.get", json!({})).await?;
        serde_json::from_value(val)
            .map_err(|e| CliError::Protocol(format!("wifi.config.get 响应解析失败: {e}")))
    }

    async fn scan_device_wifi(&self) -> Result<Vec<WifiApInfo>> {
        let val = self.rpc_call("wifi.scan", json!({})).await?;
        let list_val = val.get("aps").cloned().unwrap_or(val);
        serde_json::from_value(list_val)
            .map_err(|e| CliError::Protocol(format!("wifi.scan 响应解析失败: {e}")))
    }

    async fn clear_wifi_config(&self) -> Result<()> {
        self.rpc_call("wifi.config.clear", json!({})).await?;
        Ok(())
    }

    async fn set_location(&self, req: &LocationSetRequest) -> Result<LocationConfig> {
        let params = serde_json::to_value(req).map_err(|e| CliError::Protocol(e.to_string()))?;
        let val = self.rpc_call("location.set", params).await?;
        serde_json::from_value(val)
            .map_err(|e| CliError::Protocol(format!("location.set 响应解析失败: {e}")))
    }

    async fn get_location(&self) -> Result<LocationConfig> {
        let val = self.rpc_call("location.get", json!({})).await?;
        serde_json::from_value(val)
            .map_err(|e| CliError::Protocol(format!("location.get 响应解析失败: {e}")))
    }

    async fn set_weather_config(&self, req: &WeatherConfigRequest) -> Result<WeatherConfigStatus> {
        let params = serde_json::to_value(req).map_err(|e| CliError::Protocol(e.to_string()))?;
        let timeout = if req.sync_now {
            self.timeout.max(Duration::from_secs(45))
        } else {
            self.timeout
        };
        let val = self
            .rpc_call_with_timeout("weather.config.set", params, timeout)
            .await?;
        serde_json::from_value(val)
            .map_err(|e| CliError::Protocol(format!("weather.config.set 响应解析失败: {e}")))
    }

    async fn get_weather_config(&self) -> Result<WeatherConfigStatus> {
        let val = self.rpc_call("weather.config.get", json!({})).await?;
        serde_json::from_value(val)
            .map_err(|e| CliError::Protocol(format!("weather.config.get 响应解析失败: {e}")))
    }

    async fn clear_weather_config(&self) -> Result<WeatherConfigStatus> {
        let val = self.rpc_call("weather.config.clear", json!({})).await?;
        serde_json::from_value(val)
            .map_err(|e| CliError::Protocol(format!("weather.config.clear 响应解析失败: {e}")))
    }

    async fn refresh_network(
        &self,
        target: RefreshTarget,
        render_screen: bool,
    ) -> Result<RefreshResult> {
        let val = self
            .rpc_call_with_timeout(
                "network.refresh",
                json!({
                    "target": target.as_str(),
                    "render": render_screen,
                }),
                self.timeout.max(Duration::from_secs(45)),
            )
            .await?;
        serde_json::from_value(val)
            .map_err(|e| CliError::Protocol(format!("network.refresh 响应解析失败: {e}")))
    }
}
