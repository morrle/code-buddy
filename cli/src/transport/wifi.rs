use std::collections::HashSet;
use std::fs::File;
use std::io::Write;
use std::path::Path;
use std::time::{Duration, Instant};

use async_trait::async_trait;
use futures_util::StreamExt;
use mdns_sd::{ServiceDaemon, ServiceEvent};
use reqwest::header::{HeaderMap, HeaderValue, AUTHORIZATION, CONTENT_TYPE};
use serde_json::json;
use sha2::{Digest, Sha256};
use tokio::sync::mpsc;
use tokio_tungstenite::tungstenite::Message;
use tokio_util::sync::CancellationToken;

use crate::error::{CliError, Result};
use crate::n4p::DesktopImportPlan;
use crate::protocol::{
    BackupScope, DesktopImportResult, DesktopSlotInfo, DeviceInfo, DiscoveredDevice,
    LocationConfig, LocationSetRequest, LogLine, PowerAck, PowerAction, RefreshResult,
    RefreshTarget, TransportKind, WeatherConfigRequest, WeatherConfigStatus, WifiApInfo,
    WifiConfigRequest, WifiConfigStatus, MDNS_SERVICE_TYPE,
};
use crate::transport::{BackupTransferResult, DeviceTransport, ProgressCallback};

/// Discover code-buddy devices on the local network via mDNS (`_codebuddy._tcp.local.`).
pub async fn scan_wifi_devices(duration: Duration) -> Result<Vec<DiscoveredDevice>> {
    tokio::task::spawn_blocking(move || -> Result<Vec<DiscoveredDevice>> {
        let mdns = ServiceDaemon::new().map_err(|e| CliError::Transport {
            transport: "wifi",
            message: format!("启动 mDNS 发现服务失败: {e}"),
        })?;
        let receiver = mdns
            .browse(MDNS_SERVICE_TYPE)
            .map_err(|e| CliError::Transport {
                transport: "wifi",
                message: format!("mDNS 监听失败: {e}"),
            })?;

        let deadline = Instant::now() + duration;
        let mut seen = HashSet::new();
        let mut results = Vec::new();

        while Instant::now() < deadline {
            let remaining = deadline.saturating_duration_since(Instant::now());
            match receiver.recv_timeout(remaining.min(Duration::from_millis(250))) {
                Ok(ServiceEvent::ServiceResolved(info)) => {
                    let ip = info
                        .get_addresses_v4()
                        .into_iter()
                        .next()
                        .map(|a| a.to_string())
                        .unwrap_or_else(|| info.get_hostname().trim_end_matches('.').to_string());
                    let port = info.get_port();
                    let addr = format!("{ip}:{port}");
                    if seen.insert(addr.clone()) {
                        let fw = info
                            .get_property_val_str("fw")
                            .unwrap_or("unknown");
                        let mac = info
                            .get_property_val_str("mac")
                            .unwrap_or("-");
                        results.push(DiscoveredDevice {
                            transport: TransportKind::Wifi,
                            name: info
                                .get_fullname()
                                .split('.')
                                .next()
                                .unwrap_or("code-buddy")
                                .to_string(),
                            address: addr,
                            details: format!("mDNS {} | fw={fw} | MAC={mac}", info.get_hostname()),
                            rssi: None,
                            recommended: true,
                        });
                    }
                }
                Ok(_) => continue,
                Err(_) => continue,
            }
        }
        let _ = mdns.shutdown();
        Ok(results)
    })
    .await
    .map_err(|e| CliError::Transport {
        transport: "wifi",
        message: format!("mDNS 扫描任务异常: {e}"),
    })?
}

/// Wi-Fi HTTP REST + WebSocket transport.
pub struct WifiTransport {
    host: String,
    port: u16,
    token: Option<String>,
    client: reqwest::Client,
}

impl WifiTransport {
    pub fn new(
        host: String,
        port: u16,
        token: Option<String>,
        timeout: Duration,
    ) -> Result<Self> {
        let mut default_headers = HeaderMap::new();
        if let Some(tok) = &token {
            let hv = HeaderValue::from_str(&format!("Bearer {tok}")).map_err(|e| {
                CliError::Config(format!("无效的认证 Token: {e}"))
            })?;
            default_headers.insert(AUTHORIZATION, hv);
        }

        let client = reqwest::Client::builder()
            .no_proxy()
            .default_headers(default_headers)
            .connect_timeout(timeout.min(Duration::from_secs(10)))
            .timeout(timeout)
            .build()
            .map_err(|e| CliError::Transport {
                transport: "wifi",
                message: format!("初始化 HTTP 客户端失败: {e}"),
            })?;

        Ok(Self {
            host,
            port,
            token,
            client,
        })
    }

    fn http_url(&self, path: &str) -> String {
        format!("http://{}:{}{}", self.host, self.port, path)
    }

    fn ws_url(&self, path: &str) -> String {
        format!("ws://{}:{}{}", self.host, self.port, path)
    }

    async fn check_response(resp: reqwest::Response) -> Result<reqwest::Response> {
        let status = resp.status();
        if status.is_success() {
            return Ok(resp);
        }
        let body = resp.text().await.unwrap_or_default();
        if let Ok(json_err) = serde_json::from_str::<serde_json::Value>(&body) {
            let code = json_err
                .get("code")
                .and_then(|v| v.as_str())
                .unwrap_or(status.as_str())
                .to_string();
            let message = json_err
                .get("message")
                .or_else(|| json_err.get("error"))
                .and_then(|v| v.as_str())
                .unwrap_or(&body)
                .to_string();
            return Err(CliError::Device { code, message });
        }
        Err(CliError::Device {
            code: format!("HTTP_{}", status.as_u16()),
            message: if body.is_empty() {
                status.to_string()
            } else {
                body
            },
        })
    }

    fn map_reqwest_err(err: reqwest::Error) -> CliError {
        if err.is_timeout() {
            CliError::Timeout(format!("Wi-Fi 请求超时: {err}"))
        } else {
            CliError::Transport {
                transport: "wifi",
                message: format!("HTTP 通信失败: {err}"),
            }
        }
    }
}

#[async_trait]
impl DeviceTransport for WifiTransport {
    fn kind(&self) -> TransportKind {
        TransportKind::Wifi
    }

    fn endpoint_label(&self) -> String {
        format!("http://{}:{}", self.host, self.port)
    }

    async fn set_cli_connected(&self, connected: bool) -> Result<()> {
        let resp = self
            .client
            .post(self.http_url("/api/v1/session"))
            .json(&json!({ "connected": connected }))
            .send()
            .await
            .map_err(Self::map_reqwest_err)?;
        Self::check_response(resp).await?;
        Ok(())
    }

    async fn get_device_info(&self) -> Result<DeviceInfo> {
        let resp = self
            .client
            .get(self.http_url("/api/v1/info"))
            .send()
            .await
            .map_err(Self::map_reqwest_err)?;
        let resp = Self::check_response(resp).await?;
        resp.json::<DeviceInfo>()
            .await
            .map_err(|e| CliError::Protocol(format!("解析 /api/v1/info 失败: {e}")))
    }

    async fn list_desktops(&self) -> Result<Vec<DesktopSlotInfo>> {
        let resp = self
            .client
            .get(self.http_url("/api/v1/desktops"))
            .send()
            .await
            .map_err(Self::map_reqwest_err)?;
        let resp = Self::check_response(resp).await?;
        let val: serde_json::Value = resp
            .json()
            .await
            .map_err(|e| CliError::Protocol(format!("解析 /api/v1/desktops 失败: {e}")))?;
        let slots_val = val.get("slots").cloned().unwrap_or(val);
        serde_json::from_value(slots_val)
            .map_err(|e| CliError::Protocol(format!("桌面列表字段解析失败: {e}")))
    }

    async fn upload_desktop(
        &self,
        plan: DesktopImportPlan,
        pkg_bytes: &[u8],
        on_progress: Option<ProgressCallback>,
    ) -> Result<DesktopImportResult> {
        let crc32 = crc32fast::hash(pkg_bytes);
        let mode = if plan.is_replace() {
            "replace"
        } else {
            "append"
        };
        let url = self.http_url(&format!(
            "/api/v1/desktops?slot={}&mode={}",
            plan.slot_1based(),
            mode
        ));

        let total = pkg_bytes.len() as u64;
        if let Some(cb) = &on_progress {
            cb(0, Some(total));
        }

        let resp = self
            .client
            .post(url)
            .header(CONTENT_TYPE, "application/octet-stream")
            .header("X-Plugin-Crc32", format!("{crc32:08x}"))
            .body(pkg_bytes.to_vec())
            .send()
            .await
            .map_err(Self::map_reqwest_err)?;

        if let Some(cb) = &on_progress {
            cb(total, Some(total));
        }

        let resp = Self::check_response(resp).await?;
        resp.json::<DesktopImportResult>()
            .await
            .map_err(|e| CliError::Protocol(format!("解析导入结果失败: {e}")))
    }

    async fn remove_desktop(&self, slot_1based: usize) -> Result<()> {
        let resp = self
            .client
            .delete(self.http_url(&format!("/api/v1/desktops/{slot_1based}")))
            .send()
            .await
            .map_err(Self::map_reqwest_err)?;
        Self::check_response(resp).await?;
        Ok(())
    }

    async fn push_desktop_data(&self, payload: &serde_json::Value) -> Result<serde_json::Value> {
        let resp = self
            .client
            .post(self.http_url("/api/v1/desktops/data"))
            .json(payload)
            .send()
            .await
            .map_err(Self::map_reqwest_err)?;
        let resp = Self::check_response(resp).await?;
        resp.json::<serde_json::Value>()
            .await
            .map_err(|e| CliError::Protocol(format!("解析 /api/v1/desktops/data 响应失败: {e}")))
    }

    async fn backup_firmware(
        &self,
        scope: BackupScope,
        output_path: &Path,
        on_progress: Option<ProgressCallback>,
    ) -> Result<BackupTransferResult> {
        // Use a client without a short per-request read timeout for multi-MB firmware downloads.
        let mut builder = reqwest::Client::builder()
            .no_proxy()
            .connect_timeout(Duration::from_secs(10));
        if let Some(tok) = &self.token {
            let mut headers = HeaderMap::new();
            headers.insert(
                AUTHORIZATION,
                HeaderValue::from_str(&format!("Bearer {tok}"))
                    .map_err(|e| CliError::Config(e.to_string()))?,
            );
            builder = builder.default_headers(headers);
        }
        let dl_client = builder.build().map_err(Self::map_reqwest_err)?;

        let url = self.http_url(&format!("/api/v1/firmware/backup?scope={}", scope.as_str()));
        let resp = dl_client
            .get(url)
            .send()
            .await
            .map_err(Self::map_reqwest_err)?;
        let resp = Self::check_response(resp).await?;

        let total = resp.content_length();
        let remote_sha = resp
            .headers()
            .get("X-Firmware-Sha256")
            .and_then(|v| v.to_str().ok())
            .map(|s| s.to_string());

        if let Some(parent) = output_path.parent() {
            if !parent.as_os_str().is_empty() {
                std::fs::create_dir_all(parent)?;
            }
        }
        let mut file = File::create(output_path)?;
        let mut hasher = Sha256::new();
        let mut downloaded = 0u64;
        let mut stream = resp.bytes_stream();

        while let Some(chunk) = stream.next().await {
            let bytes = chunk.map_err(Self::map_reqwest_err)?;
            file.write_all(&bytes)?;
            hasher.update(&bytes);
            downloaded += bytes.len() as u64;
            if let Some(cb) = &on_progress {
                cb(downloaded, total);
            }
        }
        file.flush()?;

        let computed = hex::encode(hasher.finalize());
        let mut verified = false;
        if let Some(expected) = remote_sha {
            if !expected.eq_ignore_ascii_case(&computed) {
                return Err(CliError::Protocol(format!(
                    "固件备份 SHA-256 校验失败: 期望 {expected}，实际 {computed}"
                )));
            }
            verified = true;
        }

        Ok(BackupTransferResult {
            bytes_written: downloaded,
            sha256: computed,
            verified_remote_hash: verified,
            method: "wifi-http".into(),
        })
    }

    async fn stream_logs(
        &self,
        tail_lines: usize,
        tx: mpsc::Sender<LogLine>,
        cancel: CancellationToken,
    ) -> Result<()> {
        let ws_endpoint = self.ws_url(&format!("/api/v1/logs/ws?tail={tail_lines}"));
        let mut backoff = Duration::from_secs(1);

        while !cancel.is_cancelled() {
            let connect_fut = tokio_tungstenite::connect_async(&ws_endpoint);
            let ws_res = tokio::select! {
                _ = cancel.cancelled() => return Ok(()),
                res = connect_fut => res,
            };

            match ws_res {
                Ok((mut ws_stream, _)) => {
                    backoff = Duration::from_secs(1);
                    loop {
                        let next_msg = tokio::select! {
                            _ = cancel.cancelled() => return Ok(()),
                            msg = ws_stream.next() => msg,
                        };
                        match next_msg {
                            Some(Ok(Message::Text(txt))) => {
                                for line in txt.lines() {
                                    if tx.send(LogLine::parse_espidf(line)).await.is_err() {
                                        return Ok(());
                                    }
                                }
                            }
                            Some(Ok(Message::Binary(bin))) => {
                                let txt = String::from_utf8_lossy(&bin);
                                for line in txt.lines() {
                                    if tx.send(LogLine::parse_espidf(line)).await.is_err() {
                                        return Ok(());
                                    }
                                }
                            }
                            Some(Ok(Message::Close(_))) | None => break,
                            Some(Ok(_)) => continue,
                            Some(Err(_)) => break,
                        }
                    }
                }
                Err(e) => {
                    let _ = tx
                        .send(LogLine {
                            level: Some('W'),
                            timestamp_ms: None,
                            tag: Some("cli-wifi".into()),
                            message: format!(
                                "日志 WebSocket 连接失败 ({e})，{}s 后自动重连...",
                                backoff.as_secs()
                            ),
                            raw: format!("W (0) cli-wifi: 日志 WebSocket 连接失败 ({e})"),
                        })
                        .await;
                    tokio::select! {
                        _ = cancel.cancelled() => return Ok(()),
                        _ = tokio::time::sleep(backoff) => {}
                    }
                    backoff = (backoff * 2).min(Duration::from_secs(10));
                }
            }
        }
        Ok(())
    }

    async fn push_text_stream(&self, source_label: &str, text: &str) -> Result<()> {
        let resp = self
            .client
            .post(self.http_url("/api/v1/stream/text"))
            .json(&json!({
                "source": source_label,
                "text": text,
            }))
            .send()
            .await
            .map_err(Self::map_reqwest_err)?;
        Self::check_response(resp).await?;
        Ok(())
    }

    async fn clear_text_stream(&self) -> Result<()> {
        let resp = self
            .client
            .delete(self.http_url("/api/v1/stream/text"))
            .send()
            .await
            .map_err(Self::map_reqwest_err)?;
        Self::check_response(resp).await?;
        Ok(())
    }

    async fn power_control(&self, action: PowerAction, delay_ms: u32) -> Result<PowerAck> {
        let path = match action {
            PowerAction::Reboot => "/api/v1/power/reboot",
            PowerAction::Shutdown => "/api/v1/power/shutdown",
        };
        let resp = self
            .client
            .post(self.http_url(path))
            .json(&json!({ "delay_ms": delay_ms }))
            .send()
            .await
            .map_err(Self::map_reqwest_err)?;
        let resp = Self::check_response(resp).await?;
        resp.json::<PowerAck>()
            .await
            .map_err(|e| CliError::Protocol(format!("解析 {path} 响应失败: {e}")))
    }

    async fn set_wifi_config(&self, req: &WifiConfigRequest) -> Result<WifiConfigStatus> {
        let resp = self
            .client
            .post(self.http_url("/api/v1/wifi/config"))
            .json(req)
            .send()
            .await
            .map_err(Self::map_reqwest_err)?;
        let resp = Self::check_response(resp).await?;
        resp.json::<WifiConfigStatus>()
            .await
            .map_err(|e| CliError::Protocol(format!("解析 /api/v1/wifi/config 响应失败: {e}")))
    }

    async fn get_wifi_config(&self) -> Result<WifiConfigStatus> {
        let resp = self
            .client
            .get(self.http_url("/api/v1/wifi/config"))
            .send()
            .await
            .map_err(Self::map_reqwest_err)?;
        let resp = Self::check_response(resp).await?;
        resp.json::<WifiConfigStatus>()
            .await
            .map_err(|e| CliError::Protocol(format!("解析 /api/v1/wifi/config 响应失败: {e}")))
    }

    async fn scan_device_wifi(&self) -> Result<Vec<WifiApInfo>> {
        let resp = self
            .client
            .get(self.http_url("/api/v1/wifi/scan"))
            .send()
            .await
            .map_err(Self::map_reqwest_err)?;
        let resp = Self::check_response(resp).await?;
        let val: serde_json::Value = resp
            .json()
            .await
            .map_err(|e| CliError::Protocol(format!("解析 /api/v1/wifi/scan 失败: {e}")))?;
        let list_val = val.get("aps").cloned().unwrap_or(val);
        serde_json::from_value(list_val)
            .map_err(|e| CliError::Protocol(format!("Wi-Fi AP 列表解析失败: {e}")))
    }

    async fn clear_wifi_config(&self) -> Result<()> {
        let resp = self
            .client
            .delete(self.http_url("/api/v1/wifi/config"))
            .send()
            .await
            .map_err(Self::map_reqwest_err)?;
        Self::check_response(resp).await?;
        Ok(())
    }

    async fn set_location(&self, req: &LocationSetRequest) -> Result<LocationConfig> {
        let resp = self
            .client
            .post(self.http_url("/api/v1/location"))
            .json(req)
            .send()
            .await
            .map_err(Self::map_reqwest_err)?;
        let resp = Self::check_response(resp).await?;
        resp.json::<LocationConfig>()
            .await
            .map_err(|e| CliError::Protocol(format!("解析 /api/v1/location 响应失败: {e}")))
    }

    async fn get_location(&self) -> Result<LocationConfig> {
        let resp = self
            .client
            .get(self.http_url("/api/v1/location"))
            .send()
            .await
            .map_err(Self::map_reqwest_err)?;
        let resp = Self::check_response(resp).await?;
        resp.json::<LocationConfig>()
            .await
            .map_err(|e| CliError::Protocol(format!("解析 /api/v1/location 响应失败: {e}")))
    }

    async fn set_weather_config(&self, req: &WeatherConfigRequest) -> Result<WeatherConfigStatus> {
        let mut builder = self
            .client
            .post(self.http_url("/api/v1/weather/config"))
            .json(req);
        if req.sync_now {
            builder = builder.timeout(Duration::from_secs(45));
        }
        let resp = builder.send().await.map_err(Self::map_reqwest_err)?;
        let resp = Self::check_response(resp).await?;
        resp.json::<WeatherConfigStatus>()
            .await
            .map_err(|e| CliError::Protocol(format!("解析 /api/v1/weather/config 响应失败: {e}")))
    }

    async fn get_weather_config(&self) -> Result<WeatherConfigStatus> {
        let resp = self
            .client
            .get(self.http_url("/api/v1/weather/config"))
            .send()
            .await
            .map_err(Self::map_reqwest_err)?;
        let resp = Self::check_response(resp).await?;
        resp.json::<WeatherConfigStatus>()
            .await
            .map_err(|e| CliError::Protocol(format!("解析 /api/v1/weather/config 响应失败: {e}")))
    }

    async fn clear_weather_config(&self) -> Result<WeatherConfigStatus> {
        let resp = self
            .client
            .delete(self.http_url("/api/v1/weather/config"))
            .send()
            .await
            .map_err(Self::map_reqwest_err)?;
        let resp = Self::check_response(resp).await?;
        resp.json::<WeatherConfigStatus>()
            .await
            .map_err(|e| CliError::Protocol(format!("解析 /api/v1/weather/config 响应失败: {e}")))
    }

    async fn refresh_network(
        &self,
        target: RefreshTarget,
        render_screen: bool,
    ) -> Result<RefreshResult> {
        let resp = self
            .client
            .post(self.http_url("/api/v1/network/refresh"))
            .timeout(Duration::from_secs(45))
            .json(&json!({
                "target": target.as_str(),
                "render": render_screen,
            }))
            .send()
            .await
            .map_err(Self::map_reqwest_err)?;
        let resp = Self::check_response(resp).await?;
        resp.json::<RefreshResult>()
            .await
            .map_err(|e| CliError::Protocol(format!("解析 /api/v1/network/refresh 响应失败: {e}")))
    }
}
