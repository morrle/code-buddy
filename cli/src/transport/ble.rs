use std::fs::File;
use std::io::Write;
use std::path::Path;
use std::sync::atomic::{AtomicBool, AtomicU64, AtomicUsize, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant};

use async_trait::async_trait;
use base64::Engine;
use btleplug::api::{
    Central, CentralState, Characteristic, Manager as _, Peripheral as _, ScanFilter, WriteType,
};
use btleplug::platform::{Adapter, Manager, Peripheral};
use futures_util::StreamExt;
use serde_json::{json, Value};
use sha2::{Digest, Sha256};
use tokio::sync::{broadcast, mpsc, Mutex};
use tokio_util::sync::CancellationToken;

use crate::error::{CliError, Result};
use crate::n4p::DesktopImportPlan;
use crate::protocol::{
    encode_ble_frames, BackupMetadata, BackupScope, BleFrameReassembler, DesktopImportResult,
    DesktopSlotInfo, DeviceInfo, DiscoveredDevice, LocationConfig, LocationSetRequest, LogLine,
    PowerAck, PowerAction, RefreshResult, RefreshTarget, RpcRequest, RpcResponse, TransportKind,
    WeatherConfigRequest, WeatherConfigStatus, WifiApInfo, WifiConfigRequest, WifiConfigStatus,
    BLE_CHAR_LOG_TX_UUID, BLE_CHAR_RPC_RX_UUID, BLE_CHAR_RPC_TX_UUID, BLE_CHAR_STREAM_RX_UUID,
    BLE_SERVICE_UUID,
};
use crate::transport::ble_daemon::{self, BleDaemonClient, BleSessionOps};
use crate::transport::{BackupTransferResult, DeviceTransport, ProgressCallback};

/// Safe GATT payload chunk size assuming BLE 5 MTU negotiation (>= 185 bytes).
const BLE_RPC_CHUNK_PAYLOAD: usize = 160;

/// Polling cadence during early-exit BLE discovery scan.
const BLE_SCAN_POLL_INTERVAL: Duration = Duration::from_millis(120);

async fn get_ble_adapter() -> Result<Adapter> {
    let manager = Manager::new().await.map_err(|e| CliError::Transport {
        transport: "ble",
        message: format!("初始化系统蓝牙管理器失败: {e}"),
    })?;
    let adapters = manager.adapters().await.map_err(|e| CliError::Transport {
        transport: "ble",
        message: format!("获取蓝牙适配器失败: {e}"),
    })?;
    adapters
        .into_iter()
        .next()
        .ok_or_else(|| CliError::Transport {
            transport: "ble",
            message: "未找到可用的蓝牙 BLE 适配器（请确认已开启系统蓝牙并授予终端蓝牙权限）".into(),
        })
}

fn is_candidate_device(name: Option<&str>, services: &[uuid::Uuid]) -> bool {
    if services.contains(&BLE_SERVICE_UUID) {
        return true;
    }
    if let Some(n) = name {
        let lower = n.to_ascii_lowercase();
        if lower.contains("code-buddy")
            || lower.contains("codebuddy")
            || lower.contains("note4")
            || lower.contains("zectrix")
        {
            return true;
        }
    }
    false
}

/// Inspect currently discovered peripherals and return the best match immediately.
async fn find_matching_peripheral(
    adapter: &Adapter,
    target_lower: Option<&str>,
) -> Result<Option<(Peripheral, String)>> {
    let peripherals = adapter.peripherals().await.map_err(|e| CliError::Transport {
        transport: "ble",
        message: format!("枚举 BLE 外设失败: {e}"),
    })?;

    let mut fallback: Option<(Peripheral, String)> = None;

    for p in peripherals {
        let Ok(Some(props)) = p.properties().await else {
            continue;
        };
        let id_str = p.id().to_string();
        let mac_str = props.address.to_string();
        let name_str = props.local_name.clone().unwrap_or_default();
        let has_service = props.services.contains(&BLE_SERVICE_UUID);

        let is_match = match target_lower {
            Some(q) => {
                name_str.to_ascii_lowercase().contains(q)
                    || id_str.to_ascii_lowercase().contains(q)
                    || mac_str.to_ascii_lowercase().contains(q)
            }
            None => is_candidate_device(props.local_name.as_deref(), &props.services),
        };

        if !is_match {
            continue;
        }

        let label = if name_str.is_empty() {
            id_str
        } else {
            format!("{name_str} ({id_str})")
        };

        // Prefer peripherals explicitly advertising the code-buddy GATT service UUID.
        if has_service || target_lower.is_some() {
            return Ok(Some((p, label)));
        }
        if fallback.is_none() {
            fallback = Some((p, label));
        }
    }

    Ok(fallback)
}

/// Wait briefly for macOS CoreBluetooth / OS BLE adapter to reach `PoweredOn`
/// before starting a scan in a freshly spawned process.
async fn wait_adapter_powered_on(adapter: &Adapter) -> Result<()> {
    let deadline = Instant::now() + Duration::from_millis(2000);
    loop {
        match adapter.adapter_state().await {
            Ok(CentralState::PoweredOn) => return Ok(()),
            Ok(CentralState::PoweredOff) => {
                return Err(CliError::Transport {
                    transport: "ble",
                    message: "系统蓝牙当前处于关闭状态，请先开启蓝牙后再重试".into(),
                });
            }
            Ok(CentralState::Unknown) | Err(_) => {
                if Instant::now() >= deadline {
                    // Proceed optimistically if backend doesn't report adapter_state reliably.
                    return Ok(());
                }
                tokio::time::sleep(Duration::from_millis(80)).await;
            }
        }
    }
}

/// Run a single early-exit BLE scan phase with the given `ScanFilter`.
async fn scan_phase_until_match(
    adapter: &Adapter,
    filter: ScanFilter,
    target_lower: Option<&str>,
    max_duration: Duration,
) -> Result<Option<(Peripheral, String)>> {
    adapter
        .start_scan(filter)
        .await
        .map_err(|e| CliError::Transport {
            transport: "ble",
            message: format!("启动 BLE 扫描失败: {e}"),
        })?;

    let deadline = Instant::now() + max_duration;
    let mut matched = None;
    loop {
        tokio::time::sleep(BLE_SCAN_POLL_INTERVAL).await;
        if let Some(hit) = find_matching_peripheral(adapter, target_lower).await? {
            matched = Some(hit);
            break;
        }
        if Instant::now() >= deadline {
            break;
        }
    }
    let _ = adapter.stop_scan().await;
    Ok(matched)
}

/// Scan nearby BLE peripherals advertising code-buddy GATT service or matching names.
pub async fn scan_ble_devices(duration: Duration) -> Result<Vec<DiscoveredDevice>> {
    let adapter = get_ble_adapter().await?;
    wait_adapter_powered_on(&adapter).await?;
    adapter
        .start_scan(ScanFilter::default())
        .await
        .map_err(|e| CliError::Transport {
            transport: "ble",
            message: format!("启动 BLE 扫描失败: {e}"),
        })?;

    tokio::time::sleep(duration).await;
    let _ = adapter.stop_scan().await;

    let peripherals = adapter.peripherals().await.map_err(|e| CliError::Transport {
        transport: "ble",
        message: format!("读取 BLE 扫描结果失败: {e}"),
    })?;

    let mut found = Vec::new();
    for p in peripherals {
        let Ok(Some(props)) = p.properties().await else {
            continue;
        };
        if !is_candidate_device(props.local_name.as_deref(), &props.services) {
            continue;
        }
        let has_service = props.services.contains(&BLE_SERVICE_UUID);
        let name = props
            .local_name
            .unwrap_or_else(|| "code-buddy BLE".to_string());
        let addr = p.id().to_string();
        found.push(DiscoveredDevice {
            transport: TransportKind::Ble,
            name,
            address: addr,
            details: if has_service {
                format!("GATT Service {BLE_SERVICE_UUID}")
            } else {
                format!("MAC={} (name match)", props.address)
            },
            rssi: props.rssi,
            recommended: has_service,
        });
    }

    found.sort_by(|a, b| {
        b.recommended
            .cmp(&a.recommended)
            .then_with(|| b.rssi.unwrap_or(-127).cmp(&a.rssi.unwrap_or(-127)))
    });
    Ok(found)
}

/// Direct BLE GATT connection with a single background notification dispatcher.
///
/// Used directly inside the persistent BLE session daemon (or when
/// `CODE_BUDDY_BLE_NO_DAEMON=1` is set).
pub struct BleDirectClient {
    peripheral: Peripheral,
    device_label: String,
    rpc_rx: Characteristic,
    rpc_tx: Characteristic,
    log_tx: Option<Characteristic>,
    stream_rx: Option<Characteristic>,
    next_id: AtomicU64,
    rpc_lock: Mutex<()>,
    rpc_notif_rx: Mutex<mpsc::UnboundedReceiver<Vec<u8>>>,
    log_tx_broadcast: broadcast::Sender<String>,
    log_sub_lock: Mutex<()>,
    log_sub_count: AtomicUsize,
    alive: Arc<AtomicBool>,
    reader_task: Mutex<Option<tokio::task::JoinHandle<()>>>,
}

impl BleDirectClient {
    /// Discover (with adapter readiness wait + two-phase early-exit scan) and
    /// establish a direct BLE GATT connection.
    pub async fn connect(target: Option<String>, timeout: Duration) -> Result<Self> {
        let adapter = get_ble_adapter().await?;
        wait_adapter_powered_on(&adapter).await?;
        let target_lower = target.as_ref().map(|s| s.to_ascii_lowercase());

        // 1. Check already-cached peripherals first (instant on macOS CoreBluetooth if known).
        let mut matched = find_matching_peripheral(&adapter, target_lower.as_deref()).await?;

        // 2. Phase 1: When auto-discovering (`target == None`), filter by our custom 128-bit
        //    GATT Service UUID so CoreBluetooth performs hardware filtering without being drowned
        //    out by nearby beacons. Stops immediately once matched.
        let total_scan_budget = timeout.min(Duration::from_secs(8)).max(Duration::from_secs(3));
        if matched.is_none() && target_lower.is_none() {
            let phase1_limit = total_scan_budget.min(Duration::from_secs(4));
            matched = scan_phase_until_match(
                &adapter,
                ScanFilter {
                    services: vec![BLE_SERVICE_UUID],
                },
                None,
                phase1_limit,
            )
            .await?;
        }

        // 3. Phase 2 (fallback / named target): Unfiltered scan catches name-only matches,
        //    handles macOS CoreBluetooth cold-start hiccups, and covers ESP32 disconnect->re-adv delay.
        if matched.is_none() {
            let phase2_limit = if target_lower.is_none() {
                total_scan_budget
                    .saturating_sub(Duration::from_secs(4))
                    .max(Duration::from_secs(3))
            } else {
                total_scan_budget
            };
            // Brief settle pause between stop_scan and restart on CoreBluetooth.
            if target_lower.is_none() {
                tokio::time::sleep(Duration::from_millis(120)).await;
            }
            matched = scan_phase_until_match(
                &adapter,
                ScanFilter::default(),
                target_lower.as_deref(),
                phase2_limit,
            )
            .await?;
        }

        let (peripheral, device_label) = matched.ok_or_else(|| CliError::Transport {
            transport: "ble",
            message: match target {
                Some(t) => format!("未扫描到匹配的 BLE 设备 `{t}`，请确认设备已开启蓝牙广播"),
                None => "未扫描到附近的 code-buddy BLE 设备，请先运行 `code-buddy scan --ble` 确认设备广播状态".into(),
            },
        })?;

        if !peripheral.is_connected().await.unwrap_or(false) {
            let conn_timeout = timeout.max(Duration::from_secs(5));
            let mut last_err = None;
            for attempt in 0..2 {
                match tokio::time::timeout(conn_timeout, peripheral.connect()).await {
                    Ok(Ok(())) => {
                        last_err = None;
                        break;
                    }
                    Ok(Err(e)) => {
                        last_err = Some(CliError::Transport {
                            transport: "ble",
                            message: format!("BLE 连接 {device_label} 失败: {e}"),
                        });
                    }
                    Err(_) => {
                        last_err = Some(CliError::Timeout(format!(
                            "BLE 连接 {device_label} 超时"
                        )));
                    }
                }
                if attempt == 0 {
                    tokio::time::sleep(Duration::from_millis(300)).await;
                }
            }
            if let Some(err) = last_err {
                return Err(err);
            }
        }

        peripheral
            .discover_services()
            .await
            .map_err(|e| CliError::Transport {
                transport: "ble",
                message: format!("BLE GATT 服务发现失败: {e}"),
            })?;

        let chars = peripheral.characteristics();
        let rpc_rx = chars
            .iter()
            .find(|c| c.uuid == BLE_CHAR_RPC_RX_UUID)
            .cloned()
            .ok_or_else(|| CliError::Transport {
                transport: "ble",
                message: format!("设备缺少 RPC_RX 特征值 ({BLE_CHAR_RPC_RX_UUID})"),
            })?;
        let rpc_tx = chars
            .iter()
            .find(|c| c.uuid == BLE_CHAR_RPC_TX_UUID)
            .cloned()
            .ok_or_else(|| CliError::Transport {
                transport: "ble",
                message: format!("设备缺少 RPC_TX 特征值 ({BLE_CHAR_RPC_TX_UUID})"),
            })?;
        let log_tx = chars
            .iter()
            .find(|c| c.uuid == BLE_CHAR_LOG_TX_UUID)
            .cloned();
        let stream_rx = chars
            .iter()
            .find(|c| c.uuid == BLE_CHAR_STREAM_RX_UUID)
            .cloned();

        peripheral
            .subscribe(&rpc_tx)
            .await
            .map_err(|e| CliError::Transport {
                transport: "ble",
                message: format!("订阅 RPC_TX 通知失败: {e}"),
            })?;

        let mut notifications =
            peripheral
                .notifications()
                .await
                .map_err(|e| CliError::Transport {
                    transport: "ble",
                    message: format!("打开 BLE 通知流失败: {e}"),
                })?;

        let (rpc_notif_tx, rpc_notif_rx) = mpsc::unbounded_channel::<Vec<u8>>();
        let (log_tx_broadcast, _) = broadcast::channel::<String>(512);
        let alive = Arc::new(AtomicBool::new(true));

        let rpc_tx_uuid = rpc_tx.uuid;
        let log_tx_uuid = log_tx.as_ref().map(|c| c.uuid);
        let log_broadcast_bg = log_tx_broadcast.clone();
        let alive_bg = Arc::clone(&alive);

        let reader_handle = tokio::spawn(async move {
            let mut partial_log = String::new();
            while let Some(notif) = notifications.next().await {
                if notif.uuid == rpc_tx_uuid {
                    let _ = rpc_notif_tx.send(notif.value);
                } else if Some(notif.uuid) == log_tx_uuid {
                    partial_log.push_str(&String::from_utf8_lossy(&notif.value));
                    while let Some(pos) = partial_log.find('\n') {
                        let line: String = partial_log.drain(..=pos).collect();
                        let _ = log_broadcast_bg.send(line);
                    }
                    // Guard against unbounded growth if firmware sends non-newline garbage.
                    if partial_log.len() > 8192 {
                        let chunk = std::mem::take(&mut partial_log);
                        let _ = log_broadcast_bg.send(chunk);
                    }
                }
            }
            alive_bg.store(false, Ordering::Release);
        });

        Ok(Self {
            peripheral,
            device_label,
            rpc_rx,
            rpc_tx,
            log_tx,
            stream_rx,
            next_id: AtomicU64::new(1),
            rpc_lock: Mutex::new(()),
            rpc_notif_rx: Mutex::new(rpc_notif_rx),
            log_tx_broadcast,
            log_sub_lock: Mutex::new(()),
            log_sub_count: AtomicUsize::new(0),
            alive,
            reader_task: Mutex::new(Some(reader_handle)),
        })
    }

    pub fn device_label(&self) -> &str {
        &self.device_label
    }

    pub async fn is_alive(&self) -> bool {
        if !self.alive.load(Ordering::Acquire) {
            return false;
        }
        let connected = self.peripheral.is_connected().await.unwrap_or(false);
        if !connected {
            self.alive.store(false, Ordering::Release);
        }
        connected
    }

    pub async fn rpc_call(
        &self,
        method: &str,
        params: Value,
        timeout: Duration,
    ) -> Result<Value> {
        let _guard = self.rpc_lock.lock().await;
        if !self.is_alive().await {
            return Err(CliError::Transport {
                transport: "ble",
                message: "BLE 连接已断开".into(),
            });
        }

        let id = self.next_id.fetch_add(1, Ordering::Relaxed);
        let req = RpcRequest {
            id,
            method: method.to_string(),
            params,
        };
        let payload = serde_json::to_vec(&req).map_err(|e| CliError::Protocol(e.to_string()))?;
        let frames = encode_ble_frames(&payload, BLE_RPC_CHUNK_PAYLOAD);

        // Drain any stale fragments left behind by a previously timed-out RPC call.
        let mut rx = self.rpc_notif_rx.lock().await;
        while rx.try_recv().is_ok() {}

        for frame in frames {
            if let Err(e) = self
                .peripheral
                .write(&self.rpc_rx, &frame, WriteType::WithResponse)
                .await
            {
                if !self.peripheral.is_connected().await.unwrap_or(false) {
                    self.alive.store(false, Ordering::Release);
                }
                return Err(CliError::Transport {
                    transport: "ble",
                    message: format!("BLE 写入 RPC 帧失败: {e}"),
                });
            }
        }

        let mut reassembler = BleFrameReassembler::default();
        let resp_fut = async {
            while let Some(bytes) = rx.recv().await {
                if let Some(full_bytes) = reassembler.push(&bytes)? {
                    let resp: RpcResponse = serde_json::from_slice(&full_bytes).map_err(|e| {
                        CliError::Protocol(format!("BLE RPC JSON 解析失败: {e}"))
                    })?;
                    if resp.id == id {
                        return resp.into_result();
                    }
                }
            }
            self.alive.store(false, Ordering::Release);
            Err(CliError::Transport {
                transport: "ble",
                message: "BLE 通知流已意外关闭".into(),
            })
        };

        tokio::time::timeout(timeout, resp_fut)
            .await
            .map_err(|_| {
                CliError::Timeout(format!(
                    "BLE RPC `{method}` 在 {:.1}s 内未收到响应",
                    timeout.as_secs_f64()
                ))
            })?
    }

    pub async fn push_text_stream(
        &self,
        source_label: &str,
        text: &str,
        timeout: Duration,
    ) -> Result<()> {
        if let Some(stream_char) = &self.stream_rx {
            if !self.is_alive().await {
                return Err(CliError::Transport {
                    transport: "ble",
                    message: "BLE 连接已断开".into(),
                });
            }
            let payload = serde_json::to_vec(&json!({
                "source": source_label,
                "text": text,
            }))
            .map_err(|e| CliError::Protocol(e.to_string()))?;
            for frame in encode_ble_frames(&payload, BLE_RPC_CHUNK_PAYLOAD) {
                self.peripheral
                    .write(stream_char, &frame, WriteType::WithoutResponse)
                    .await
                    .map_err(|e| CliError::Transport {
                        transport: "ble",
                        message: format!("BLE 写入文本流失败: {e}"),
                    })?;
            }
            Ok(())
        } else {
            self.rpc_call(
                "stream.push",
                json!({
                    "source": source_label,
                    "text": text,
                }),
                timeout,
            )
            .await?;
            Ok(())
        }
    }

    pub async fn acquire_log_stream(
        &self,
        tail_lines: usize,
        timeout: Duration,
    ) -> Result<broadcast::Receiver<String>> {
        let log_char = self.log_tx.as_ref().ok_or_else(|| CliError::Transport {
            transport: "ble",
            message: format!("设备不支持 BLE 日志流特征值 ({BLE_CHAR_LOG_TX_UUID})"),
        })?;

        let _lock = self.log_sub_lock.lock().await;
        // Subscribe to broadcast channel BEFORE enabling firmware notifications so no tail lines are lost.
        let rx = self.log_tx_broadcast.subscribe();
        let prev = self.log_sub_count.fetch_add(1, Ordering::AcqRel);
        if prev == 0 {
            if let Err(e) = self.peripheral.subscribe(log_char).await {
                self.log_sub_count.fetch_sub(1, Ordering::AcqRel);
                return Err(CliError::Transport {
                    transport: "ble",
                    message: format!("订阅 BLE 日志特征值失败: {e}"),
                });
            }
        }
        let _ = self
            .rpc_call(
                "logs.subscribe",
                json!({ "enabled": true, "tail": tail_lines }),
                timeout,
            )
            .await;
        Ok(rx)
    }

    pub async fn release_log_stream(&self, timeout: Duration) {
        let _lock = self.log_sub_lock.lock().await;
        let prev = self.log_sub_count.load(Ordering::Acquire);
        if prev == 0 {
            return;
        }
        let remaining = self.log_sub_count.fetch_sub(1, Ordering::AcqRel) - 1;
        if remaining == 0 {
            let _ = self
                .rpc_call("logs.subscribe", json!({ "enabled": false }), timeout)
                .await;
            if let Some(log_char) = &self.log_tx {
                let _ = self.peripheral.unsubscribe(log_char).await;
            }
        }
    }

    pub async fn disconnect(&self) {
        self.alive.store(false, Ordering::Release);
        if let Some(handle) = self.reader_task.lock().await.take() {
            handle.abort();
        }
        if let Some(log_char) = &self.log_tx {
            let _ = self.peripheral.unsubscribe(log_char).await;
        }
        let _ = self.peripheral.unsubscribe(&self.rpc_tx).await;
        let _ = self.peripheral.disconnect().await;
    }
}

#[async_trait]
impl BleSessionOps for BleDirectClient {
    fn device_label(&self) -> String {
        self.device_label.clone()
    }

    async fn is_alive(&self) -> bool {
        BleDirectClient::is_alive(self).await
    }

    async fn rpc_call(&self, method: &str, params: Value, timeout: Duration) -> Result<Value> {
        BleDirectClient::rpc_call(self, method, params, timeout).await
    }

    async fn push_text_stream(
        &self,
        source_label: &str,
        text: &str,
        timeout: Duration,
    ) -> Result<()> {
        BleDirectClient::push_text_stream(self, source_label, text, timeout).await
    }

    async fn acquire_log_stream(
        &self,
        tail_lines: usize,
        timeout: Duration,
    ) -> Result<broadcast::Receiver<String>> {
        BleDirectClient::acquire_log_stream(self, tail_lines, timeout).await
    }

    async fn release_log_stream(&self, timeout: Duration) {
        BleDirectClient::release_log_stream(self, timeout).await
    }

    async fn disconnect(&self) {
        BleDirectClient::disconnect(self).await
    }
}

enum BleBackend {
    Direct(Arc<BleDirectClient>),
    Daemon(BleDaemonClient),
}

/// Bluetooth Low Energy (BLE GATT) transport backed by a persistent local session daemon
/// (keeps BLE active across CLI invocations, auto-disconnecting after 3 minutes of inactivity).
pub struct BleTransport {
    backend: BleBackend,
    device_label: String,
    timeout: Duration,
}

impl BleTransport {
    pub async fn connect(target: Option<String>, timeout: Duration) -> Result<Self> {
        let disable_daemon = std::env::var("CODE_BUDDY_BLE_NO_DAEMON")
            .map(|v| matches!(v.trim(), "1" | "true" | "TRUE" | "yes"))
            .unwrap_or(false);

        if disable_daemon {
            let direct = Arc::new(BleDirectClient::connect(target, timeout).await?);
            let label = direct.device_label().to_string();
            return Ok(Self {
                backend: BleBackend::Direct(direct),
                device_label: label,
                timeout,
            });
        }

        let daemon_client = ble_daemon::connect_or_spawn(target, timeout).await?;
        let label = daemon_client.device_label().to_string();
        Ok(Self {
            backend: BleBackend::Daemon(daemon_client),
            device_label: label,
            timeout,
        })
    }

    async fn rpc_call(&self, method: &str, params: Value) -> Result<Value> {
        match &self.backend {
            BleBackend::Direct(d) => d.rpc_call(method, params, self.timeout).await,
            BleBackend::Daemon(c) => c.rpc_call(method, params, self.timeout).await,
        }
    }
}

#[async_trait]
impl DeviceTransport for BleTransport {
    fn kind(&self) -> TransportKind {
        TransportKind::Ble
    }

    fn endpoint_label(&self) -> String {
        format!("ble://{}", self.device_label)
    }

    async fn set_cli_connected(&self, connected: bool) -> Result<()> {
        self.rpc_call("session.set", json!({ "connected": connected }))
            .await?;
        Ok(())
    }

    async fn get_device_info(&self) -> Result<DeviceInfo> {
        let val = self.rpc_call("system.info", json!({})).await?;
        serde_json::from_value(val)
            .map_err(|e| CliError::Protocol(format!("BLE system.info 解析失败: {e}")))
    }

    async fn list_desktops(&self) -> Result<Vec<DesktopSlotInfo>> {
        let val = self.rpc_call("desktop.list", json!({})).await?;
        let slots_val = val.get("slots").cloned().unwrap_or(val);
        serde_json::from_value(slots_val)
            .map_err(|e| CliError::Protocol(format!("BLE desktop.list 解析失败: {e}")))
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
            .unwrap_or(512) as usize;

        let total = pkg_bytes.len() as u64;
        let mut sent = 0usize;
        let b64 = base64::engine::general_purpose::STANDARD;

        while sent < pkg_bytes.len() {
            let end = (sent + chunk_size).min(pkg_bytes.len());
            self.rpc_call(
                "desktop.upload.chunk",
                json!({
                    "transfer_id": transfer_id,
                    "offset": sent,
                    "data_b64": b64.encode(&pkg_bytes[sent..end]),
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
            .map_err(|e| CliError::Protocol(format!("BLE desktop.upload.commit 解析失败: {e}")))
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
            .map_err(|e| CliError::Protocol(format!("BLE backup.begin 解析失败: {e}")))?;

        if let Some(parent) = output_path.parent() {
            if !parent.as_os_str().is_empty() {
                std::fs::create_dir_all(parent)?;
            }
        }
        let mut out_file = File::create(output_path)?;
        let mut hasher = Sha256::new();
        let mut offset = 0u64;
        let chunk_size = meta.chunk_size.max(256) as u64;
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
                .ok_or_else(|| CliError::Protocol("BLE backup chunk 缺少 data_b64".into()))?;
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
                    "BLE 固件备份 SHA-256 校验失败: 期望 {expected}，实际 {computed}"
                )));
            }
            verified = true;
        }

        Ok(BackupTransferResult {
            bytes_written: offset,
            sha256: computed,
            verified_remote_hash: verified,
            method: "ble-gatt".into(),
        })
    }

    async fn stream_logs(
        &self,
        tail_lines: usize,
        tx: mpsc::Sender<LogLine>,
        cancel: CancellationToken,
    ) -> Result<()> {
        match &self.backend {
            BleBackend::Direct(d) => {
                let mut rx = d.acquire_log_stream(tail_lines, self.timeout).await?;
                loop {
                    let evt = tokio::select! {
                        _ = cancel.cancelled() => break,
                        res = rx.recv() => res,
                    };
                    match evt {
                        Ok(line) => {
                            if tx.send(LogLine::parse_espidf(&line)).await.is_err() {
                                break;
                            }
                        }
                        Err(broadcast::error::RecvError::Lagged(_)) => continue,
                        Err(broadcast::error::RecvError::Closed) => break,
                    }
                }
                d.release_log_stream(Duration::from_secs(2)).await;
                Ok(())
            }
            BleBackend::Daemon(c) => c.stream_logs(tail_lines, tx, cancel).await,
        }
    }

    async fn push_text_stream(&self, source_label: &str, text: &str) -> Result<()> {
        match &self.backend {
            BleBackend::Direct(d) => d.push_text_stream(source_label, text, self.timeout).await,
            BleBackend::Daemon(c) => {
                c.push_text_stream(source_label, text, self.timeout).await
            }
        }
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
            .map_err(|e| CliError::Protocol(format!("BLE {method} 响应解析失败: {e}")))
    }

    async fn set_wifi_config(&self, req: &WifiConfigRequest) -> Result<WifiConfigStatus> {
        let params = serde_json::to_value(req).map_err(|e| CliError::Protocol(e.to_string()))?;
        let val = self.rpc_call("wifi.config.set", params).await?;
        serde_json::from_value(val)
            .map_err(|e| CliError::Protocol(format!("BLE wifi.config.set 解析失败: {e}")))
    }

    async fn get_wifi_config(&self) -> Result<WifiConfigStatus> {
        let val = self.rpc_call("wifi.config.get", json!({})).await?;
        serde_json::from_value(val)
            .map_err(|e| CliError::Protocol(format!("BLE wifi.config.get 解析失败: {e}")))
    }

    async fn scan_device_wifi(&self) -> Result<Vec<WifiApInfo>> {
        let val = self.rpc_call("wifi.scan", json!({})).await?;
        let list_val = val.get("aps").cloned().unwrap_or(val);
        serde_json::from_value(list_val)
            .map_err(|e| CliError::Protocol(format!("BLE wifi.scan 解析失败: {e}")))
    }

    async fn clear_wifi_config(&self) -> Result<()> {
        self.rpc_call("wifi.config.clear", json!({})).await?;
        Ok(())
    }

    async fn set_location(&self, req: &LocationSetRequest) -> Result<LocationConfig> {
        let params = serde_json::to_value(req).map_err(|e| CliError::Protocol(e.to_string()))?;
        let val = self.rpc_call("location.set", params).await?;
        serde_json::from_value(val)
            .map_err(|e| CliError::Protocol(format!("BLE location.set 解析失败: {e}")))
    }

    async fn get_location(&self) -> Result<LocationConfig> {
        let val = self.rpc_call("location.get", json!({})).await?;
        serde_json::from_value(val)
            .map_err(|e| CliError::Protocol(format!("BLE location.get 解析失败: {e}")))
    }

    async fn set_weather_config(&self, req: &WeatherConfigRequest) -> Result<WeatherConfigStatus> {
        let params = serde_json::to_value(req).map_err(|e| CliError::Protocol(e.to_string()))?;
        let val = self.rpc_call("weather.config.set", params).await?;
        serde_json::from_value(val)
            .map_err(|e| CliError::Protocol(format!("BLE weather.config.set 解析失败: {e}")))
    }

    async fn get_weather_config(&self) -> Result<WeatherConfigStatus> {
        let val = self.rpc_call("weather.config.get", json!({})).await?;
        serde_json::from_value(val)
            .map_err(|e| CliError::Protocol(format!("BLE weather.config.get 解析失败: {e}")))
    }

    async fn clear_weather_config(&self) -> Result<WeatherConfigStatus> {
        let val = self.rpc_call("weather.config.clear", json!({})).await?;
        serde_json::from_value(val)
            .map_err(|e| CliError::Protocol(format!("BLE weather.config.clear 解析失败: {e}")))
    }

    async fn refresh_network(
        &self,
        target: RefreshTarget,
        render_screen: bool,
    ) -> Result<RefreshResult> {
        let val = self
            .rpc_call(
                "network.refresh",
                json!({
                    "target": target.as_str(),
                    "render": render_screen,
                }),
            )
            .await?;
        serde_json::from_value(val)
            .map_err(|e| CliError::Protocol(format!("BLE network.refresh 解析失败: {e}")))
    }
}
