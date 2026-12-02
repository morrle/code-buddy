use std::fs::{self, OpenOptions};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::Stdio;
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant, SystemTime};

use async_trait::async_trait;
use chrono::Utc;
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use tokio::io::{AsyncBufReadExt, AsyncRead, AsyncReadExt, AsyncWrite, AsyncWriteExt, BufReader};
use tokio::net::{TcpListener, TcpStream};
use tokio::sync::{broadcast, mpsc, Mutex, Notify};
use tokio_util::sync::CancellationToken;
use uuid::Uuid;

use crate::config::CliConfig;
use crate::error::{CliError, Result};
use crate::protocol::LogLine;
use crate::transport::ble::BleDirectClient;

/// Default idle timeout before the background BLE daemon disconnects automatically (3 minutes).
pub const DEFAULT_BLE_IDLE_SECS: u64 = 180;

/// Read effective idle timeout (seconds), honoring `CODE_BUDDY_BLE_IDLE_SECS` if set.
pub fn configured_idle_secs() -> u64 {
    std::env::var("CODE_BUDDY_BLE_IDLE_SECS")
        .ok()
        .and_then(|s| s.trim().parse::<u64>().ok())
        .map(|s| s.max(5))
        .unwrap_or(DEFAULT_BLE_IDLE_SECS)
}

/// Abstract BLE GATT session operations used by the daemon server.
/// Implemented by `BleDirectClient` in production and mocked in unit tests.
#[async_trait]
pub trait BleSessionOps: Send + Sync + 'static {
    fn device_label(&self) -> String;
    async fn is_alive(&self) -> bool;
    async fn rpc_call(&self, method: &str, params: Value, timeout: Duration) -> Result<Value>;
    async fn push_text_stream(
        &self,
        source_label: &str,
        text: &str,
        timeout: Duration,
    ) -> Result<()>;
    async fn acquire_log_stream(
        &self,
        tail_lines: usize,
        timeout: Duration,
    ) -> Result<broadcast::Receiver<String>>;
    async fn release_log_stream(&self, timeout: Duration);
    async fn disconnect(&self);
}

/// Persisted metadata describing the currently active local BLE session daemon.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct DaemonState {
    pub pid: u32,
    pub tcp_port: u16,
    pub token: String,
    pub target: Option<String>,
    pub device_label: String,
    pub idle_timeout_secs: u64,
    pub started_at: String,
}

/// Live status snapshot returned by the daemon `ping` operation.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct DaemonStatus {
    pub pid: u32,
    pub device_label: String,
    pub target: Option<String>,
    pub connected: bool,
    pub idle_timeout_secs: u64,
    pub idle_remaining_secs: u64,
    pub active_log_clients: usize,
}

#[derive(Debug, Deserialize)]
struct DaemonRequest {
    token: String,
    op: String,
    #[serde(default)]
    method: Option<String>,
    #[serde(default)]
    params: Value,
    #[serde(default)]
    timeout_ms: Option<u64>,
    #[serde(default)]
    source: Option<String>,
    #[serde(default)]
    text: Option<String>,
    #[serde(default)]
    tail: Option<usize>,
    #[serde(default)]
    notify_device: Option<bool>,
    #[serde(default)]
    touch: Option<bool>,
}

/// Path to `ble-daemon.json` stored alongside `config.toml` (honors `CODE_BUDDY_CONFIG`).
pub fn daemon_state_path() -> Result<PathBuf> {
    let cfg_path = CliConfig::config_path()?;
    let dir = cfg_path
        .parent()
        .map(Path::to_path_buf)
        .unwrap_or_else(|| PathBuf::from("."));
    Ok(dir.join("ble-daemon.json"))
}

fn daemon_lock_path(state_path: &Path) -> PathBuf {
    state_path.with_extension("lock")
}

// ============================================================================
// Cross-platform local loopback IPC (127.0.0.1 ephemeral port + random token)
// ============================================================================

struct LocalListener {
    inner: TcpListener,
    port: u16,
}

impl LocalListener {
    async fn bind() -> Result<Self> {
        let inner = TcpListener::bind(("127.0.0.1", 0))
            .await
            .map_err(|e| CliError::Transport {
                transport: "ble",
                message: format!("绑定本地 BLE 代理端口失败: {e}"),
            })?;
        let port = inner.local_addr()?.port();
        Ok(Self { inner, port })
    }

    async fn accept(&self) -> std::io::Result<TcpStream> {
        let (stream, _) = self.inner.accept().await?;
        let _ = stream.set_nodelay(true);
        Ok(stream)
    }
}

async fn connect_local_stream(state: &DaemonState) -> std::io::Result<TcpStream> {
    let stream = TcpStream::connect(("127.0.0.1", state.tcp_port)).await?;
    let _ = stream.set_nodelay(true);
    Ok(stream)
}

// ============================================================================
// State file & startup lock helpers
// ============================================================================

fn read_daemon_state(state_path: &Path) -> Option<DaemonState> {
    let raw = fs::read_to_string(state_path).ok()?;
    serde_json::from_str(&raw).ok()
}

fn write_daemon_state_atomic(state_path: &Path, state: &DaemonState) -> Result<()> {
    if let Some(parent) = state_path.parent() {
        fs::create_dir_all(parent)?;
    }
    let tmp = state_path.with_extension(format!("json.tmp.{}", std::process::id()));
    let encoded = serde_json::to_string_pretty(state)
        .map_err(|e| CliError::Protocol(format!("序列化 BLE 守护状态失败: {e}")))?;
    fs::write(&tmp, encoded)?;
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        let _ = fs::set_permissions(&tmp, fs::Permissions::from_mode(0o600));
    }
    fs::rename(&tmp, state_path)?;
    Ok(())
}

fn remove_state_if_token_matches(state_path: &Path, token: &str) {
    if let Some(current) = read_daemon_state(state_path) {
        if current.token == token {
            let _ = fs::remove_file(state_path);
        }
    }
}

fn remove_stale_daemon_files(state_path: &Path) {
    let _ = fs::remove_file(state_path);
}

fn write_startup_marker(path: Option<&Path>, content: &str) {
    let Some(p) = path else { return };
    let tmp = p.with_extension("tmp");
    if fs::write(&tmp, content).is_ok() {
        let _ = fs::rename(&tmp, p);
    } else {
        let _ = fs::write(p, content);
    }
}

struct SpawnLockGuard {
    path: PathBuf,
}

impl Drop for SpawnLockGuard {
    fn drop(&mut self) {
        let _ = fs::remove_file(&self.path);
    }
}

async fn acquire_spawn_lock(lock_path: &Path, wait_limit: Duration) -> Result<SpawnLockGuard> {
    if let Some(parent) = lock_path.parent() {
        fs::create_dir_all(parent)?;
    }
    let deadline = Instant::now() + wait_limit;
    loop {
        match OpenOptions::new()
            .write(true)
            .create_new(true)
            .open(lock_path)
        {
            Ok(mut f) => {
                let _ = writeln!(f, "{}", std::process::id());
                return Ok(SpawnLockGuard {
                    path: lock_path.to_path_buf(),
                });
            }
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {
                // Clean up abandoned lock files older than 20 seconds.
                if let Ok(meta) = fs::metadata(lock_path) {
                    if let Ok(modified) = meta.modified() {
                        if SystemTime::now()
                            .duration_since(modified)
                            .unwrap_or_default()
                            > Duration::from_secs(20)
                        {
                            let _ = fs::remove_file(lock_path);
                            continue;
                        }
                    }
                }
                if Instant::now() >= deadline {
                    // Best-effort takeover after wait timeout.
                    let _ = fs::remove_file(lock_path);
                    continue;
                }
                tokio::time::sleep(Duration::from_millis(80)).await;
            }
            Err(e) => return Err(CliError::Io(e)),
        }
    }
}

fn target_matches(requested: Option<&str>, state: &DaemonState) -> bool {
    match requested {
        None => true,
        Some(req) => {
            let req_l = req.to_ascii_lowercase();
            state
                .target
                .as_deref()
                .map(|t| t.to_ascii_lowercase() == req_l)
                .unwrap_or(false)
                || state.device_label.to_ascii_lowercase().contains(&req_l)
        }
    }
}

// ============================================================================
// Daemon Server Implementation
// ============================================================================

struct ActiveOpGuard {
    counter: Arc<AtomicUsize>,
    last_activity: Arc<Mutex<Instant>>,
}

impl Drop for ActiveOpGuard {
    fn drop(&mut self) {
        self.counter.fetch_sub(1, Ordering::AcqRel);
        if let Ok(mut ts) = self.last_activity.try_lock() {
            *ts = Instant::now();
        }
    }
}

struct DaemonShared<T: BleSessionOps> {
    ops: Arc<T>,
    token: String,
    target: Option<String>,
    idle_timeout: Duration,
    last_activity: Arc<Mutex<Instant>>,
    active_ops: Arc<AtomicUsize>,
    active_log_clients: Arc<AtomicUsize>,
    shutdown_tx: broadcast::Sender<bool>,
    shutdown_requested: Arc<AtomicBool>,
    disconnected_done: Arc<Notify>,
}

impl<T: BleSessionOps> DaemonShared<T> {
    async fn touch_activity(&self) {
        let mut ts = self.last_activity.lock().await;
        *ts = Instant::now();
    }

    async fn idle_remaining_secs(&self) -> u64 {
        if self.active_ops.load(Ordering::Acquire) > 0
            || self.active_log_clients.load(Ordering::Acquire) > 0
        {
            return self.idle_timeout.as_secs();
        }
        let elapsed = self.last_activity.lock().await.elapsed();
        self.idle_timeout.saturating_sub(elapsed).as_secs()
    }

    fn trigger_shutdown(&self, notify_device: bool) {
        if !self.shutdown_requested.swap(true, Ordering::AcqRel) {
            let _ = self.shutdown_tx.send(notify_device);
        }
    }
}

/// Entrypoint for the hidden `code-buddy ble-daemon` background process.
pub async fn run_ble_daemon(
    target: Option<String>,
    idle_secs: u64,
    connect_timeout_secs: u64,
    state_file: Option<PathBuf>,
    startup_file: Option<PathBuf>,
) -> Result<()> {
    let state_path = match state_file {
        Some(p) => p,
        None => daemon_state_path()?,
    };
    let connect_timeout = Duration::from_secs(connect_timeout_secs.max(3));
    let idle_timeout = Duration::from_secs(idle_secs.max(5));

    let direct = match BleDirectClient::connect(target.clone(), connect_timeout).await {
        Ok(c) => Arc::new(c),
        Err(e) => {
            write_startup_marker(
                startup_file.as_deref(),
                &format!("ERRJSON:{}\n", encode_cli_error(&e)),
            );
            return Err(e);
        }
    };

    if let Err(e) = serve_daemon_with_ops(
        direct,
        &state_path,
        target,
        idle_timeout,
        startup_file.as_deref(),
    )
    .await
    {
        write_startup_marker(
            startup_file.as_deref(),
            &format!("ERRJSON:{}\n", encode_cli_error(&e)),
        );
        return Err(e);
    }
    Ok(())
}

/// Run the local IPC daemon loop backed by any `BleSessionOps` implementation.
pub async fn serve_daemon_with_ops<T: BleSessionOps>(
    ops: Arc<T>,
    state_path: &Path,
    target: Option<String>,
    idle_timeout: Duration,
    startup_file: Option<&Path>,
) -> Result<()> {
    let listener = LocalListener::bind().await?;
    let token = Uuid::new_v4().to_string();
    let device_label = ops.device_label();

    let state = DaemonState {
        pid: std::process::id(),
        tcp_port: listener.port,
        token: token.clone(),
        target: target.clone(),
        device_label,
        idle_timeout_secs: idle_timeout.as_secs(),
        started_at: Utc::now().to_rfc3339(),
    };

    write_daemon_state_atomic(state_path, &state)?;
    write_startup_marker(startup_file, "OK\n");

    let (shutdown_tx, mut shutdown_rx) = broadcast::channel::<bool>(4);
    let shared = Arc::new(DaemonShared {
        ops,
        token: token.clone(),
        target,
        idle_timeout,
        last_activity: Arc::new(Mutex::new(Instant::now())),
        active_ops: Arc::new(AtomicUsize::new(0)),
        active_log_clients: Arc::new(AtomicUsize::new(0)),
        shutdown_tx: shutdown_tx.clone(),
        shutdown_requested: Arc::new(AtomicBool::new(false)),
        disconnected_done: Arc::new(Notify::new()),
    });

    // Background watchdog: checks BLE link health + 3-minute idle auto-disconnect.
    let watchdog_shared = Arc::clone(&shared);
    let tick_interval = (idle_timeout / 4)
        .min(Duration::from_millis(500))
        .max(Duration::from_millis(25));
    let watchdog = tokio::spawn(async move {
        let mut ticker = tokio::time::interval(tick_interval);
        ticker.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Delay);
        let mut wd_shutdown = watchdog_shared.shutdown_tx.subscribe();
        loop {
            tokio::select! {
                _ = wd_shutdown.recv() => break,
                _ = ticker.tick() => {
                    if !watchdog_shared.ops.is_alive().await {
                        watchdog_shared.trigger_shutdown(false);
                        break;
                    }
                    let ops_busy = watchdog_shared.active_ops.load(Ordering::Acquire);
                    let log_clients = watchdog_shared.active_log_clients.load(Ordering::Acquire);
                    if ops_busy == 0 && log_clients == 0 {
                        let elapsed = watchdog_shared.last_activity.lock().await.elapsed();
                        if elapsed >= watchdog_shared.idle_timeout {
                            watchdog_shared.trigger_shutdown(true);
                            break;
                        }
                    }
                }
            }
        }
    });

    // Accept client connections until shutdown is signaled.
    let mut acceptor = listener;
    let notify_device_on_exit =
        run_daemon_event_loop(&shared, &mut shutdown_rx, &mut acceptor).await;

    watchdog.abort();

    // Cleanly inform device (clears `>_` CLI badge) and close the BLE GATT link.
    if notify_device_on_exit && shared.ops.is_alive().await {
        let _ = shared
            .ops
            .rpc_call(
                "session.set",
                json!({ "connected": false }),
                Duration::from_millis(1500),
            )
            .await;
    }
    shared.ops.disconnect().await;

    remove_state_if_token_matches(state_path, &token);
    shared.disconnected_done.notify_waiters();

    // Give any in-flight `shutdown` client a brief moment to flush its `{ "ok": true }` reply.
    tokio::time::sleep(Duration::from_millis(40)).await;
    Ok(())
}

#[async_trait]
trait StreamAcceptor {
    type Stream: AsyncRead + AsyncWrite + Unpin + Send + 'static;
    async fn accept_next(&mut self) -> Option<Self::Stream>;
}

#[async_trait]
impl StreamAcceptor for LocalListener {
    type Stream = TcpStream;
    async fn accept_next(&mut self) -> Option<Self::Stream> {
        self.accept().await.ok()
    }
}

async fn run_daemon_event_loop<T, A>(
    shared: &Arc<DaemonShared<T>>,
    shutdown_rx: &mut broadcast::Receiver<bool>,
    acceptor: &mut A,
) -> bool
where
    T: BleSessionOps,
    A: StreamAcceptor + Send,
{
    loop {
        tokio::select! {
            res = shutdown_rx.recv() => {
                return res.unwrap_or(true);
            }
            accepted = acceptor.accept_next() => {
                let Some(stream) = accepted else { continue };
                let sh = Arc::clone(shared);
                tokio::spawn(async move {
                    let _ = handle_client_connection(stream, sh).await;
                });
            }
        }
    }
}

fn encode_cli_error(err: &CliError) -> Value {
    match err {
        CliError::Device { code, message } => json!({
            "ok": false,
            "err_kind": "device",
            "code": code,
            "message": message,
        }),
        CliError::Timeout(msg) => json!({
            "ok": false,
            "err_kind": "timeout",
            "message": msg,
        }),
        CliError::Protocol(msg) => json!({
            "ok": false,
            "err_kind": "protocol",
            "message": msg,
        }),
        CliError::Transport { message, .. } => json!({
            "ok": false,
            "err_kind": "transport",
            "message": message,
        }),
        other => json!({
            "ok": false,
            "err_kind": "transport",
            "message": other.to_string(),
        }),
    }
}

fn decode_startup_error(trimmed: &str) -> CliError {
    if let Some(raw_json) = trimmed.strip_prefix("ERRJSON:") {
        if let Ok(val) = serde_json::from_str::<Value>(raw_json) {
            return decode_cli_error(&val);
        }
    }
    let err_msg = trimmed.strip_prefix("ERR:").unwrap_or(trimmed).to_string();
    CliError::Transport {
        transport: "ble",
        message: err_msg,
    }
}

fn decode_cli_error(val: &Value) -> CliError {
    let kind = val.get("err_kind").and_then(|v| v.as_str()).unwrap_or("transport");
    let msg = val
        .get("message")
        .and_then(|v| v.as_str())
        .unwrap_or("BLE 代理请求失败")
        .to_string();
    match kind {
        "device" => CliError::Device {
            code: val
                .get("code")
                .and_then(|v| v.as_str())
                .unwrap_or("UNKNOWN")
                .to_string(),
            message: msg,
        },
        "timeout" => CliError::Timeout(msg),
        "protocol" => CliError::Protocol(msg),
        _ => CliError::Transport {
            transport: "ble",
            message: msg,
        },
    }
}

async fn write_json_line<W: AsyncWrite + Unpin>(writer: &mut W, val: &Value) -> std::io::Result<()> {
    let mut line = val.to_string();
    line.push('\n');
    writer.write_all(line.as_bytes()).await?;
    writer.flush().await
}

async fn handle_client_connection<S, T>(stream: S, shared: Arc<DaemonShared<T>>) -> std::io::Result<()>
where
    S: AsyncRead + AsyncWrite + Unpin,
    T: BleSessionOps,
{
    let (read_half, mut write_half) = tokio::io::split(stream);
    let mut reader = BufReader::new(read_half);
    let mut first_line = String::new();
    let n = reader.read_line(&mut first_line).await?;
    if n == 0 {
        return Ok(());
    }

    let req: DaemonRequest = match serde_json::from_str(first_line.trim()) {
        Ok(r) => r,
        Err(e) => {
            let _ = write_json_line(
                &mut write_half,
                &json!({ "ok": false, "err_kind": "protocol", "message": format!("无效的代理请求: {e}") }),
            )
            .await;
            return Ok(());
        }
    };

    if req.token != shared.token {
        let _ = write_json_line(
            &mut write_half,
            &json!({ "ok": false, "err_kind": "transport", "message": "BLE 代理认证令牌不匹配" }),
        )
        .await;
        return Ok(());
    }

    match req.op.as_str() {
        "ping" => {
            if req.touch.unwrap_or(false) {
                shared.touch_activity().await;
            }
            let connected = shared.ops.is_alive().await;
            let status = DaemonStatus {
                pid: std::process::id(),
                device_label: shared.ops.device_label(),
                target: shared.target.clone(),
                connected,
                idle_timeout_secs: shared.idle_timeout.as_secs(),
                idle_remaining_secs: shared.idle_remaining_secs().await,
                active_log_clients: shared.active_log_clients.load(Ordering::Acquire),
            };
            let _ = write_json_line(
                &mut write_half,
                &json!({ "ok": true, "status": status }),
            )
            .await;
        }
        "rpc" => {
            shared.touch_activity().await;
            shared.active_ops.fetch_add(1, Ordering::AcqRel);
            let _op_guard = ActiveOpGuard {
                counter: Arc::clone(&shared.active_ops),
                last_activity: Arc::clone(&shared.last_activity),
            };

            let method = req.method.unwrap_or_default();
            let timeout = Duration::from_millis(req.timeout_ms.unwrap_or(10_000).max(500));
            let reply = match shared.ops.rpc_call(&method, req.params, timeout).await {
                Ok(result) => json!({ "ok": true, "result": result }),
                Err(e) => {
                    if !shared.ops.is_alive().await {
                        shared.trigger_shutdown(false);
                    }
                    encode_cli_error(&e)
                }
            };
            shared.touch_activity().await;
            let _ = write_json_line(&mut write_half, &reply).await;
        }
        "stream_push" => {
            shared.touch_activity().await;
            shared.active_ops.fetch_add(1, Ordering::AcqRel);
            let _op_guard = ActiveOpGuard {
                counter: Arc::clone(&shared.active_ops),
                last_activity: Arc::clone(&shared.last_activity),
            };

            let source = req.source.unwrap_or_default();
            let text = req.text.unwrap_or_default();
            let timeout = Duration::from_millis(req.timeout_ms.unwrap_or(10_000).max(500));
            let reply = match shared.ops.push_text_stream(&source, &text, timeout).await {
                Ok(()) => json!({ "ok": true }),
                Err(e) => {
                    if !shared.ops.is_alive().await {
                        shared.trigger_shutdown(false);
                    }
                    encode_cli_error(&e)
                }
            };
            shared.touch_activity().await;
            let _ = write_json_line(&mut write_half, &reply).await;
        }
        "stream_logs" => {
            shared.touch_activity().await;
            shared.active_log_clients.fetch_add(1, Ordering::AcqRel);
            let tail = req.tail.unwrap_or(0);
            let timeout = Duration::from_millis(req.timeout_ms.unwrap_or(10_000).max(500));

            let rx_res = shared.ops.acquire_log_stream(tail, timeout).await;
            let mut log_rx = match rx_res {
                Ok(rx) => rx,
                Err(e) => {
                    shared.active_log_clients.fetch_sub(1, Ordering::AcqRel);
                    shared.touch_activity().await;
                    let _ = write_json_line(&mut write_half, &encode_cli_error(&e)).await;
                    return Ok(());
                }
            };

            if write_json_line(&mut write_half, &json!({ "ok": true }))
                .await
                .is_err()
            {
                shared.active_log_clients.fetch_sub(1, Ordering::AcqRel);
                shared.touch_activity().await;
                shared.ops.release_log_stream(Duration::from_secs(2)).await;
                return Ok(());
            }

            let mut shutdown_rx = shared.shutdown_tx.subscribe();
            let mut eof_buf = [0u8; 64];

            loop {
                tokio::select! {
                    _ = shutdown_rx.recv() => break,
                    read_res = reader.read(&mut eof_buf) => {
                        match read_res {
                            Ok(0) | Err(_) => break,
                            Ok(_) => {}
                        }
                    }
                    recv_res = log_rx.recv() => {
                        match recv_res {
                            Ok(line) => {
                                if write_json_line(&mut write_half, &json!({ "line": line })).await.is_err() {
                                    break;
                                }
                            }
                            Err(broadcast::error::RecvError::Lagged(_)) => continue,
                            Err(broadcast::error::RecvError::Closed) => break,
                        }
                    }
                }
            }

            shared.active_log_clients.fetch_sub(1, Ordering::AcqRel);
            shared.touch_activity().await;
            shared.ops.release_log_stream(Duration::from_secs(2)).await;
        }
        "shutdown" => {
            let notify_device = req.notify_device.unwrap_or(true);
            let done_notified = shared.disconnected_done.notified();
            shared.trigger_shutdown(notify_device);
            let _ = tokio::time::timeout(Duration::from_secs(3), done_notified).await;
            let _ = write_json_line(&mut write_half, &json!({ "ok": true })).await;
        }
        other => {
            let _ = write_json_line(
                &mut write_half,
                &json!({ "ok": false, "err_kind": "protocol", "message": format!("未知代理操作: {other}") }),
            )
            .await;
        }
    }

    Ok(())
}

// ============================================================================
// Daemon Client Helpers
// ============================================================================

#[derive(Debug, Clone)]
pub struct BleDaemonClient {
    state: DaemonState,
}

impl BleDaemonClient {
    pub fn device_label(&self) -> &str {
        &self.state.device_label
    }

    pub fn idle_timeout_secs(&self) -> u64 {
        self.state.idle_timeout_secs
    }

    async fn send_request_on_stream<S: AsyncRead + AsyncWrite + Unpin>(
        mut stream: S,
        req: Value,
        io_timeout: Duration,
    ) -> Result<Value> {
        let fut = async {
            write_json_line(&mut stream, &req).await.map_err(|e| CliError::Transport {
                transport: "ble",
                message: format!("发送 BLE 代理请求失败: {e}"),
            })?;
            let mut reader = BufReader::new(stream);
            let mut line = String::new();
            let n = reader.read_line(&mut line).await.map_err(|e| CliError::Transport {
                transport: "ble",
                message: format!("读取 BLE 代理响应失败: {e}"),
            })?;
            if n == 0 {
                return Err(CliError::Transport {
                    transport: "ble",
                    message: "BLE 持久会话代理已关闭连接".into(),
                });
            }
            serde_json::from_str::<Value>(line.trim()).map_err(|e| {
                CliError::Protocol(format!("解析 BLE 代理响应失败: {e}"))
            })
        };

        tokio::time::timeout(io_timeout, fut).await.map_err(|_| {
            CliError::Timeout(format!(
                "BLE 代理请求在 {:.1}s 内超时",
                io_timeout.as_secs_f64()
            ))
        })?
    }

    async fn send_request(&self, req: Value, io_timeout: Duration) -> Result<Value> {
        let stream = connect_local_stream(&self.state).await.map_err(|e| {
            CliError::Transport {
                transport: "ble",
                message: format!("连接本地 BLE 持久会话代理失败: {e}"),
            }
        })?;
        Self::send_request_on_stream(stream, req, io_timeout).await
    }

    pub async fn ping(&self) -> Result<DaemonStatus> {
        let resp = self
            .send_request(
                json!({
                    "token": self.state.token,
                    "op": "ping",
                    "touch": false,
                }),
                Duration::from_secs(2),
            )
            .await?;
        if !resp.get("ok").and_then(|v| v.as_bool()).unwrap_or(false) {
            return Err(decode_cli_error(&resp));
        }
        serde_json::from_value(resp.get("status").cloned().unwrap_or(Value::Null))
            .map_err(|e| CliError::Protocol(format!("解析 BLE 代理状态失败: {e}")))
    }

    pub async fn rpc_call(
        &self,
        method: &str,
        params: Value,
        timeout: Duration,
    ) -> Result<Value> {
        let resp = self
            .send_request(
                json!({
                    "token": self.state.token,
                    "op": "rpc",
                    "method": method,
                    "params": params,
                    "timeout_ms": timeout.as_millis() as u64,
                }),
                timeout + Duration::from_secs(3),
            )
            .await?;
        if resp.get("ok").and_then(|v| v.as_bool()).unwrap_or(false) {
            Ok(resp.get("result").cloned().unwrap_or(Value::Null))
        } else {
            Err(decode_cli_error(&resp))
        }
    }

    pub async fn push_text_stream(
        &self,
        source_label: &str,
        text: &str,
        timeout: Duration,
    ) -> Result<()> {
        let resp = self
            .send_request(
                json!({
                    "token": self.state.token,
                    "op": "stream_push",
                    "source": source_label,
                    "text": text,
                    "timeout_ms": timeout.as_millis() as u64,
                }),
                timeout + Duration::from_secs(3),
            )
            .await?;
        if resp.get("ok").and_then(|v| v.as_bool()).unwrap_or(false) {
            Ok(())
        } else {
            Err(decode_cli_error(&resp))
        }
    }

    async fn stream_logs_on_stream<S: AsyncRead + AsyncWrite + Unpin>(
        mut stream: S,
        token: &str,
        tail_lines: usize,
        tx: mpsc::Sender<LogLine>,
        cancel: CancellationToken,
    ) -> Result<()> {
        write_json_line(
            &mut stream,
            &json!({
                "token": token,
                "op": "stream_logs",
                "tail": tail_lines,
                "timeout_ms": 10_000u64,
            }),
        )
        .await
        .map_err(|e| CliError::Transport {
            transport: "ble",
            message: format!("请求 BLE 日志流失败: {e}"),
        })?;

        let mut reader = BufReader::new(stream);
        let mut header_line = String::new();
        let n = tokio::time::timeout(Duration::from_secs(8), reader.read_line(&mut header_line))
            .await
            .map_err(|_| CliError::Timeout("等待 BLE 日志流响应超时".into()))?
            .map_err(|e| CliError::Transport {
                transport: "ble",
                message: format!("读取 BLE 日志流握手失败: {e}"),
            })?;
        if n == 0 {
            return Err(CliError::Transport {
                transport: "ble",
                message: "BLE 日志代理连接意外关闭".into(),
            });
        }
        let header: Value = serde_json::from_str(header_line.trim())
            .map_err(|e| CliError::Protocol(format!("解析 BLE 日志流握手失败: {e}")))?;
        if !header.get("ok").and_then(|v| v.as_bool()).unwrap_or(false) {
            return Err(decode_cli_error(&header));
        }

        let mut line_buf = String::new();
        loop {
            line_buf.clear();
            let read_res = tokio::select! {
                _ = cancel.cancelled() => break,
                res = reader.read_line(&mut line_buf) => res,
            };
            match read_res {
                Ok(0) => break,
                Ok(_) => {
                    if let Ok(val) = serde_json::from_str::<Value>(line_buf.trim()) {
                        if let Some(raw_line) = val.get("line").and_then(|v| v.as_str()) {
                            if tx.send(LogLine::parse_espidf(raw_line)).await.is_err() {
                                break;
                            }
                        }
                    }
                }
                Err(_) => break,
            }
        }
        Ok(())
    }

    pub async fn stream_logs(
        &self,
        tail_lines: usize,
        tx: mpsc::Sender<LogLine>,
        cancel: CancellationToken,
    ) -> Result<()> {
        let stream = connect_local_stream(&self.state).await.map_err(|e| {
            CliError::Transport {
                transport: "ble",
                message: format!("连接本地 BLE 日志代理失败: {e}"),
            }
        })?;
        Self::stream_logs_on_stream(stream, &self.state.token, tail_lines, tx, cancel).await
    }

    pub async fn shutdown(&self, notify_device: bool) -> Result<()> {
        let resp = self
            .send_request(
                json!({
                    "token": self.state.token,
                    "op": "shutdown",
                    "notify_device": notify_device,
                }),
                Duration::from_secs(4),
            )
            .await?;
        if resp.get("ok").and_then(|v| v.as_bool()).unwrap_or(false) {
            Ok(())
        } else {
            Err(decode_cli_error(&resp))
        }
    }
}

/// Query status of the currently running BLE persistent daemon (if any) without spawning one.
pub async fn query_daemon_status() -> Option<DaemonStatus> {
    let state_path = daemon_state_path().ok()?;
    let state = read_daemon_state(&state_path)?;
    let client = BleDaemonClient { state };
    match client.ping().await {
        Ok(st) if st.connected => Some(st),
        _ => None,
    }
}

/// Gracefully disconnect and stop any running BLE persistent daemon.
/// Returns `Ok(true)` if an active daemon was stopped, `Ok(false)` if none was running.
pub async fn shutdown_daemon(notify_device: bool) -> Result<bool> {
    let state_path = daemon_state_path()?;
    let Some(state) = read_daemon_state(&state_path) else {
        return Ok(false);
    };
    let client = BleDaemonClient {
        state: state.clone(),
    };
    match client.shutdown(notify_device).await {
        Ok(()) => Ok(true),
        Err(_) => {
            // Stale daemon metadata — clean up files so future runs start fresh.
            remove_stale_daemon_files(&state_path);
            Ok(false)
        }
    }
}

async fn try_reuse_live_daemon(
    state_path: &Path,
    target: Option<&str>,
) -> Option<BleDaemonClient> {
    let state = read_daemon_state(state_path)?;
    let client = BleDaemonClient {
        state: state.clone(),
    };
    match client.ping().await {
        Ok(st) if st.connected => {
            if target_matches(target, &state) {
                Some(client)
            } else {
                // User explicitly asked for a different BLE target; close old daemon first.
                let _ = client.shutdown(true).await;
                None
            }
        }
        _ => {
            remove_stale_daemon_files(state_path);
            None
        }
    }
}

/// Connect to an already-active local BLE daemon, or spawn a detached background daemon
/// holding a persistent BLE GATT connection (with 3-minute idle auto-disconnect).
pub async fn connect_or_spawn(
    target: Option<String>,
    timeout: Duration,
) -> Result<BleDaemonClient> {
    let state_path = daemon_state_path()?;

    // Fast path: reuse an already-active persistent BLE daemon (<1ms).
    if let Some(client) = try_reuse_live_daemon(&state_path, target.as_deref()).await {
        return Ok(client);
    }

    // Serialize concurrent daemon spawns so two CLI invocations don't race over the single BLE peripheral.
    let lock_path = daemon_lock_path(&state_path);
    let _lock = acquire_spawn_lock(&lock_path, Duration::from_secs(12)).await?;

    // Re-check after acquiring lock in case a peer CLI just finished starting the daemon.
    if let Some(client) = try_reuse_live_daemon(&state_path, target.as_deref()).await {
        return Ok(client);
    }

    let exe = std::env::current_exe().map_err(|e| CliError::Transport {
        transport: "ble",
        message: format!("无法定位当前 code-buddy 可执行文件: {e}"),
    })?;

    let idle_secs = configured_idle_secs();
    let connect_timeout_secs = timeout.as_secs().max(6);
    let startup_file = std::env::temp_dir().join(format!(
        "cb-ble-start-{}-{}.tmp",
        std::process::id(),
        Uuid::new_v4()
    ));

    let mut cmd = std::process::Command::new(&exe);
    cmd.arg("ble-daemon")
        .arg("--idle-secs")
        .arg(idle_secs.to_string())
        .arg("--connect-timeout")
        .arg(connect_timeout_secs.to_string())
        .arg("--state-file")
        .arg(&state_path)
        .arg("--startup-file")
        .arg(&startup_file)
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::null());

    if let Some(ref t) = target {
        cmd.arg("--target").arg(t);
    }

    // Detach into its own process group so Ctrl+C in foreground CLI commands
    // (such as `code-buddy logs` or `code-buddy agent serve`) does NOT kill the BLE daemon.
    #[cfg(unix)]
    {
        use std::os::unix::process::CommandExt;
        cmd.process_group(0);
    }
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        const CREATE_NEW_PROCESS_GROUP: u32 = 0x0000_0200;
        const DETACHED_PROCESS: u32 = 0x0000_0008;
        cmd.creation_flags(CREATE_NEW_PROCESS_GROUP | DETACHED_PROCESS);
    }

    let mut child = cmd.spawn().map_err(|e| CliError::Transport {
        transport: "ble",
        message: format!("启动 BLE 后台连接代理失败: {e}"),
    })?;

    let wait_deadline = Instant::now() + Duration::from_secs(connect_timeout_secs + 8);
    loop {
        if let Ok(marker) = fs::read_to_string(&startup_file) {
            let _ = fs::remove_file(&startup_file);
            let trimmed = marker.trim();
            if trimmed == "OK" {
                if let Some(client) = try_reuse_live_daemon(&state_path, target.as_deref()).await {
                    return Ok(client);
                }
                return Err(CliError::Transport {
                    transport: "ble",
                    message: "BLE 后台代理已就绪但无法建立本地 IPC 连接".into(),
                });
            }
            return Err(decode_startup_error(trimmed));
        }

        if let Ok(Some(exit_status)) = child.try_wait() {
            // Check marker one final time in case child wrote it right before exiting.
            if let Ok(marker) = fs::read_to_string(&startup_file) {
                let _ = fs::remove_file(&startup_file);
                return Err(decode_startup_error(marker.trim()));
            }
            return Err(CliError::Transport {
                transport: "ble",
                message: format!("BLE 后台代理提前退出 ({exit_status})"),
            });
        }

        if Instant::now() >= wait_deadline {
            let _ = child.kill();
            let _ = fs::remove_file(&startup_file);
            return Err(CliError::Timeout("等待 BLE 后台代理连接设备超时".into()));
        }

        tokio::time::sleep(Duration::from_millis(50)).await;
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::AtomicUsize;

    struct MockBleSession {
        label: String,
        alive: AtomicBool,
        rpc_calls: Mutex<Vec<String>>,
        log_tx: broadcast::Sender<String>,
        log_sub_active: AtomicUsize,
        disconnected: AtomicBool,
    }

    impl MockBleSession {
        fn new() -> Self {
            let (log_tx, _) = broadcast::channel(64);
            Self {
                label: "code-buddy-mock (AA:BB:CC:DD:EE:FF)".into(),
                alive: AtomicBool::new(true),
                rpc_calls: Mutex::new(Vec::new()),
                log_tx,
                log_sub_active: AtomicUsize::new(0),
                disconnected: AtomicBool::new(false),
            }
        }
    }

    #[async_trait]
    impl BleSessionOps for MockBleSession {
        fn device_label(&self) -> String {
            self.label.clone()
        }

        async fn is_alive(&self) -> bool {
            self.alive.load(Ordering::Acquire)
        }

        async fn rpc_call(&self, method: &str, params: Value, _timeout: Duration) -> Result<Value> {
            self.rpc_calls.lock().await.push(method.to_string());
            Ok(json!({ "echo_method": method, "params": params }))
        }

        async fn push_text_stream(
            &self,
            source_label: &str,
            text: &str,
            _timeout: Duration,
        ) -> Result<()> {
            self.rpc_calls
                .lock()
                .await
                .push(format!("stream:{source_label}:{text}"));
            Ok(())
        }

        async fn acquire_log_stream(
            &self,
            _tail_lines: usize,
            _timeout: Duration,
        ) -> Result<broadcast::Receiver<String>> {
            self.log_sub_active.fetch_add(1, Ordering::AcqRel);
            Ok(self.log_tx.subscribe())
        }

        async fn release_log_stream(&self, _timeout: Duration) {
            self.log_sub_active.fetch_sub(1, Ordering::AcqRel);
        }

        async fn disconnect(&self) {
            self.alive.store(false, Ordering::Release);
            self.disconnected.store(true, Ordering::Release);
        }
    }

    #[async_trait]
    impl StreamAcceptor for mpsc::UnboundedReceiver<tokio::io::DuplexStream> {
        type Stream = tokio::io::DuplexStream;
        async fn accept_next(&mut self) -> Option<Self::Stream> {
            self.recv().await
        }
    }

    /// Start the real daemon event loop + idle watchdog over an in-memory duplex acceptor
    /// so tests run deterministically even inside network-isolated sandboxes.
    async fn spawn_in_memory_daemon(
        mock: Arc<MockBleSession>,
        state_path: PathBuf,
        idle_timeout: Duration,
    ) -> (
        String,
        mpsc::UnboundedSender<tokio::io::DuplexStream>,
        tokio::task::JoinHandle<()>,
    ) {
        let token = Uuid::new_v4().to_string();
        let state = DaemonState {
            pid: std::process::id(),
            tcp_port: 0,
            token: token.clone(),
            target: None,
            device_label: mock.device_label(),
            idle_timeout_secs: idle_timeout.as_secs(),
            started_at: Utc::now().to_rfc3339(),
        };
        write_daemon_state_atomic(&state_path, &state).unwrap();

        let (conn_tx, mut conn_rx) = mpsc::unbounded_channel::<tokio::io::DuplexStream>();
        let (shutdown_tx, mut shutdown_rx) = broadcast::channel::<bool>(4);
        let shared = Arc::new(DaemonShared {
            ops: mock,
            token: token.clone(),
            target: None,
            idle_timeout,
            last_activity: Arc::new(Mutex::new(Instant::now())),
            active_ops: Arc::new(AtomicUsize::new(0)),
            active_log_clients: Arc::new(AtomicUsize::new(0)),
            shutdown_tx: shutdown_tx.clone(),
            shutdown_requested: Arc::new(AtomicBool::new(false)),
            disconnected_done: Arc::new(Notify::new()),
        });

        let wd_shared = Arc::clone(&shared);
        let tick = (idle_timeout / 4)
            .min(Duration::from_millis(500))
            .max(Duration::from_millis(20));
        let watchdog = tokio::spawn(async move {
            let mut ticker = tokio::time::interval(tick);
            ticker.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Delay);
            let mut wd_sd = wd_shared.shutdown_tx.subscribe();
            loop {
                tokio::select! {
                    _ = wd_sd.recv() => break,
                    _ = ticker.tick() => {
                        if !wd_shared.ops.is_alive().await {
                            wd_shared.trigger_shutdown(false);
                            break;
                        }
                        if wd_shared.active_ops.load(Ordering::Acquire) == 0
                            && wd_shared.active_log_clients.load(Ordering::Acquire) == 0
                            && wd_shared.last_activity.lock().await.elapsed() >= wd_shared.idle_timeout
                        {
                            wd_shared.trigger_shutdown(true);
                            break;
                        }
                    }
                }
            }
        });

        let tok_c = token.clone();
        let handle = tokio::spawn(async move {
            let notify_device =
                run_daemon_event_loop(&shared, &mut shutdown_rx, &mut conn_rx).await;
            watchdog.abort();
            if notify_device && shared.ops.is_alive().await {
                let _ = shared
                    .ops
                    .rpc_call(
                        "session.set",
                        json!({ "connected": false }),
                        Duration::from_millis(1500),
                    )
                    .await;
            }
            shared.ops.disconnect().await;
            remove_state_if_token_matches(&state_path, &tok_c);
            shared.disconnected_done.notify_waiters();
            tokio::time::sleep(Duration::from_millis(20)).await;
        });

        (token, conn_tx, handle)
    }

    async fn duplex_req(
        conn_tx: &mpsc::UnboundedSender<tokio::io::DuplexStream>,
        req: Value,
    ) -> Value {
        let (client_end, server_end) = tokio::io::duplex(8192);
        conn_tx.send(server_end).unwrap();
        BleDaemonClient::send_request_on_stream(client_end, req, Duration::from_secs(2))
            .await
            .unwrap()
    }

    #[tokio::test]
    async fn daemon_multiplexes_rpc_and_logs_and_shuts_down_cleanly() {
        let dir = tempfile::tempdir().unwrap();
        let state_path = dir.path().join("ble-daemon.json");
        let mock = Arc::new(MockBleSession::new());

        let (token, conn_tx, server) =
            spawn_in_memory_daemon(Arc::clone(&mock), state_path.clone(), Duration::from_secs(30))
                .await;

        // 1. Multiple RPC calls reuse the same persistent daemon
        let r1 = duplex_req(
            &conn_tx,
            json!({ "token": token, "op": "rpc", "method": "system.info", "params": {} }),
        )
        .await;
        assert_eq!(r1["ok"], true);
        assert_eq!(r1["result"]["echo_method"], "system.info");

        let r2 = duplex_req(
            &conn_tx,
            json!({ "token": token, "op": "rpc", "method": "desktop.push_data", "params": { "plugin_id": "desktop2_agent" } }),
        )
        .await;
        assert_eq!(r2["ok"], true);
        assert_eq!(r2["result"]["echo_method"], "desktop.push_data");

        // 2. Concurrent log streaming + RPC call
        let (log_tx, mut log_rx) = mpsc::channel::<LogLine>(16);
        let cancel = CancellationToken::new();
        let (log_client_end, log_server_end) = tokio::io::duplex(8192);
        conn_tx.send(log_server_end).unwrap();
        let tok_log = token.clone();
        let log_cancel = cancel.clone();
        let log_task = tokio::spawn(async move {
            BleDaemonClient::stream_logs_on_stream(log_client_end, &tok_log, 10, log_tx, log_cancel)
                .await
                .unwrap();
        });

        for _ in 0..40 {
            if mock.log_sub_active.load(Ordering::Acquire) > 0 {
                break;
            }
            tokio::time::sleep(Duration::from_millis(15)).await;
        }
        assert_eq!(mock.log_sub_active.load(Ordering::Acquire), 1);

        // Push a log line while simultaneously sending an RPC
        let _ = mock
            .log_tx
            .send("I (1234) note4_cli_ble: hello persistent ble\n".into());
        let r3 = duplex_req(
            &conn_tx,
            json!({ "token": token, "op": "rpc", "method": "desktop.list", "params": {} }),
        )
        .await;
        assert_eq!(r3["ok"], true);
        assert_eq!(r3["result"]["echo_method"], "desktop.list");

        let got_log = tokio::time::timeout(Duration::from_secs(2), log_rx.recv())
            .await
            .unwrap()
            .unwrap();
        assert!(got_log.raw.contains("hello persistent ble"));

        // Stop log client and verify refcount drops back to 0
        cancel.cancel();
        log_task.await.unwrap();
        for _ in 0..40 {
            if mock.log_sub_active.load(Ordering::Acquire) == 0 {
                break;
            }
            tokio::time::sleep(Duration::from_millis(15)).await;
        }
        assert_eq!(mock.log_sub_active.load(Ordering::Acquire), 0);

        // 3. Explicit disconnect triggers session.set(false) + BLE disconnect + state cleanup
        let sd = duplex_req(
            &conn_tx,
            json!({ "token": token, "op": "shutdown", "notify_device": true }),
        )
        .await;
        assert_eq!(sd["ok"], true);
        server.await.unwrap();

        assert!(mock.disconnected.load(Ordering::Acquire));
        assert!(!state_path.exists());
        let calls = mock.rpc_calls.lock().await;
        assert_eq!(calls.last().map(String::as_str), Some("session.set"));
    }

    #[tokio::test]
    async fn daemon_auto_disconnects_after_idle_timeout_and_pauses_while_streaming() {
        let dir = tempfile::tempdir().unwrap();
        let state_path = dir.path().join("ble-idle.json");
        let mock = Arc::new(MockBleSession::new());

        let (token, conn_tx, server) = spawn_in_memory_daemon(
            Arc::clone(&mock),
            state_path.clone(),
            Duration::from_millis(200),
        )
        .await;

        // Keep an active log stream longer than idle timeout — daemon MUST stay alive
        let (log_tx, _log_rx) = mpsc::channel::<LogLine>(8);
        let cancel = CancellationToken::new();
        let (log_client_end, log_server_end) = tokio::io::duplex(8192);
        conn_tx.send(log_server_end).unwrap();
        let tok_log = token.clone();
        let log_cancel = cancel.clone();
        let log_task = tokio::spawn(async move {
            let _ = BleDaemonClient::stream_logs_on_stream(
                log_client_end,
                &tok_log,
                0,
                log_tx,
                log_cancel,
            )
            .await;
        });

        tokio::time::sleep(Duration::from_millis(320)).await;
        let ping = duplex_req(&conn_tx, json!({ "token": token, "op": "ping" })).await;
        assert_eq!(ping["ok"], true);
        assert_eq!(ping["status"]["connected"], true);
        assert_eq!(ping["status"]["active_log_clients"], 1);

        // Close log stream; daemon should now auto-disconnect after ~200ms of inactivity
        cancel.cancel();
        log_task.await.unwrap();

        tokio::time::timeout(Duration::from_secs(2), server)
            .await
            .expect("daemon should exit after idle timeout")
            .unwrap();

        assert!(mock.disconnected.load(Ordering::Acquire));
        assert!(!state_path.exists());
        let calls = mock.rpc_calls.lock().await;
        assert!(calls.iter().any(|m| m == "session.set"));
    }
}
