use std::fs::File;
use std::io::{BufRead, BufReader, Seek, SeekFrom};
use std::path::PathBuf;
use std::process::Stdio;
use std::time::Duration;

use colored::*;
use futures_util::{SinkExt, StreamExt};
use reqwest::header::{HeaderMap, HeaderName, HeaderValue};
use serde_json::Value;
use tokio::io::{AsyncBufReadExt, BufReader as AsyncBufReader};
use tokio::process::Command;
use tokio::sync::mpsc;
use tokio_tungstenite::tungstenite::client::IntoClientRequest;
use tokio_tungstenite::tungstenite::Message;
use tokio_util::sync::CancellationToken;

use crate::cli::{GlobalArgs, HttpStreamMode, StreamArgs, StreamSource};
use crate::commands::connect_active_transport;
use crate::error::{CliError, Result};
use crate::protocol::{sanitize_for_firmware_stream, validate_firmware_utf8_text};
use crate::transport::DeviceTransport;

pub async fn run_stream(args: StreamArgs, global: &GlobalArgs) -> Result<()> {
    let (_profile, transport) = connect_active_transport(global).await?;
    run_stream_with_transport(transport.as_ref(), args.source, global.json).await
}

pub async fn run_stream_with_transport(
    transport: &dyn DeviceTransport,
    source: StreamSource,
    json_output: bool,
) -> Result<()> {
    match source {
        StreamSource::Clear => {
            transport.clear_text_stream().await?;
            if json_output {
                println!("{{\"ok\":true,\"cleared\":true}}");
            } else {
                println!(
                    "{} 已清空负一屏文本流，设备已恢复系统资源监控视图。",
                    "✓".green().bold()
                );
            }
            Ok(())
        }
        StreamSource::Text { message, label } => {
            let clean = sanitize_for_firmware_stream(&message, true);
            validate_firmware_utf8_text(&clean)?;
            let _ = transport.set_cli_connected(true).await;
            let payload = if clean.ends_with('\n') {
                clean
            } else {
                format!("{clean}\n")
            };
            transport.push_text_stream(&label, &payload).await?;
            if json_output {
                println!("{{\"ok\":true,\"bytes\":{}}}", payload.len());
            } else {
                println!(
                    "{} 已推送 {} 字节文本到负一屏 [{}]。",
                    "✓".green().bold(),
                    payload.len(),
                    label
                );
            }
            Ok(())
        }
        StreamSource::Log {
            file,
            exec,
            label,
            from_start,
            flush_ms,
            keep_ansi,
        } => {
            run_log_stream(
                transport,
                file,
                exec,
                label,
                from_start,
                flush_ms,
                !keep_ansi,
                json_output,
            )
            .await
        }
        StreamSource::Http {
            url,
            mode,
            method,
            headers,
            body,
            interval,
            json_path,
            label,
            flush_ms,
        } => {
            run_http_stream(
                transport,
                url,
                mode,
                method,
                headers,
                body,
                interval,
                json_path,
                label,
                flush_ms,
                json_output,
            )
            .await
        }
        StreamSource::Ws {
            url,
            headers,
            send,
            json_path,
            label,
            reconnect,
            flush_ms,
        } => {
            run_ws_stream(
                transport,
                url,
                headers,
                send,
                json_path,
                label,
                reconnect,
                flush_ms,
                json_output,
            )
            .await
        }
    }
}

/// Shared batching & rate-limited pump that forwards incoming lines to the firmware Minus-One screen.
async fn pump_lines_to_device(
    transport: &dyn DeviceTransport,
    label: &str,
    mut rx: mpsc::Receiver<String>,
    flush_ms: u64,
    strip_ansi: bool,
    cancel: CancellationToken,
    json_output: bool,
) -> Result<()> {
    let _ = transport.set_cli_connected(true).await;
    let mut ticker = tokio::time::interval(Duration::from_millis(flush_ms.max(50)));
    ticker.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Skip);

    let mut pending = String::new();
    let mut total_lines = 0u64;

    loop {
        tokio::select! {
            _ = cancel.cancelled() => break,
            maybe = rx.recv() => {
                match maybe {
                    Some(raw_line) => {
                        let clean = sanitize_for_firmware_stream(&raw_line, strip_ansi);
                        if clean.trim().is_empty() {
                            continue;
                        }
                        pending.push_str(&clean);
                        if !pending.ends_with('\n') {
                            pending.push('\n');
                        }
                        total_lines += 1;

                        // Flush immediately if buffer grows large so latency stays low.
                        if pending.len() >= 1024 {
                            flush_chunk(transport, label, &mut pending, json_output).await?;
                        }
                    }
                    None => {
                        if !pending.is_empty() {
                            flush_chunk(transport, label, &mut pending, json_output).await?;
                        }
                        break;
                    }
                }
            }
            _ = ticker.tick() => {
                if !pending.is_empty() {
                    flush_chunk(transport, label, &mut pending, json_output).await?;
                }
            }
        }
    }

    if !pending.is_empty() {
        let _ = flush_chunk(transport, label, &mut pending, json_output).await;
    }
    if !json_output {
        eprintln!(
            "\n{} 推流已停止，共向固件推送 {} 行文本。",
            "●".cyan(),
            total_lines
        );
    }
    Ok(())
}

async fn flush_chunk(
    transport: &dyn DeviceTransport,
    label: &str,
    pending: &mut String,
    json_output: bool,
) -> Result<()> {
    let chunk = std::mem::take(pending);
    if validate_firmware_utf8_text(&chunk).is_err() {
        return Ok(());
    }
    transport.push_text_stream(label, &chunk).await?;
    if !json_output {
        for line in chunk.lines() {
            println!("{} {}", "→".green(), line);
        }
    }
    Ok(())
}

#[allow(clippy::too_many_arguments)]
async fn run_log_stream(
    transport: &dyn DeviceTransport,
    file: Option<PathBuf>,
    exec: Option<String>,
    label: String,
    from_start: bool,
    flush_ms: u64,
    strip_ansi: bool,
    json_output: bool,
) -> Result<()> {
    let cancel = CancellationToken::new();
    let cancel_sig = cancel.clone();
    tokio::spawn(async move {
        let _ = tokio::signal::ctrl_c().await;
        cancel_sig.cancel();
    });

    let (tx, rx) = mpsc::channel::<String>(256);

    if let Some(cmd_str) = exec {
        if !json_output {
            eprintln!(
                "{} 正在执行命令并实时推流到 [{}]: {}",
                "●".cyan(),
                transport.endpoint_label(),
                cmd_str.bold()
            );
        }
        let tx_clone = tx.clone();
        let c = cancel.clone();
        tokio::spawn(async move {
            #[cfg(target_os = "windows")]
            let mut cmd = {
                let mut c = Command::new("cmd");
                c.args(["/C", &cmd_str]);
                c
            };
            #[cfg(not(target_os = "windows"))]
            let mut cmd = {
                let mut c = Command::new("sh");
                c.args(["-c", &cmd_str]);
                c
            };
            cmd.stdout(Stdio::piped()).stderr(Stdio::piped());
            if let Ok(mut child) = cmd.spawn() {
                let stdout = child.stdout.take();
                let stderr = child.stderr.take();
                let tx_out = tx_clone.clone();
                let c_out = c.clone();
                let h1 = tokio::spawn(async move {
                    if let Some(out) = stdout {
                        let mut lines = AsyncBufReader::new(out).lines();
                        while !c_out.is_cancelled() {
                            match lines.next_line().await {
                                Ok(Some(l)) => {
                                    if tx_out.send(l).await.is_err() {
                                        break;
                                    }
                                }
                                _ => break,
                            }
                        }
                    }
                });
                let tx_err = tx_clone;
                let c_err = c.clone();
                let h2 = tokio::spawn(async move {
                    if let Some(err) = stderr {
                        let mut lines = AsyncBufReader::new(err).lines();
                        while !c_err.is_cancelled() {
                            match lines.next_line().await {
                                Ok(Some(l)) => {
                                    if tx_err.send(l).await.is_err() {
                                        break;
                                    }
                                }
                                _ => break,
                            }
                        }
                    }
                });
                let _ = tokio::join!(h1, h2);
                let _ = child.wait().await;
            }
        });
        drop(tx);
    } else if let Some(path) = file.filter(|p| p.as_os_str() != "-") {
        if !path.exists() {
            return Err(CliError::Io(std::io::Error::new(
                std::io::ErrorKind::NotFound,
                format!("日志文件不存在: {}", path.display()),
            )));
        }
        if !json_output {
            eprintln!(
                "{} 正在跟踪日志文件 {} 并推流到 [{}] (Ctrl+C 停止)...",
                "●".cyan(),
                path.display(),
                transport.endpoint_label()
            );
        }
        let c = cancel.clone();
        tokio::task::spawn_blocking(move || {
            let Ok(mut f) = File::open(&path) else {
                return;
            };
            if !from_start {
                let _ = f.seek(SeekFrom::End(0));
            }
            let mut pos = f.stream_position().unwrap_or(0);
            let mut reader = BufReader::new(f);
            let mut line = String::new();

            while !c.is_cancelled() {
                line.clear();
                match reader.read_line(&mut line) {
                    Ok(0) => {
                        // Detect log truncation / rotation.
                        if let Ok(meta) = std::fs::metadata(&path) {
                            if meta.len() < pos {
                                if let Ok(nf) = File::open(&path) {
                                    pos = 0;
                                    reader = BufReader::new(nf);
                                    continue;
                                }
                            }
                        }
                        std::thread::sleep(Duration::from_millis(150));
                    }
                    Ok(n) => {
                        pos += n as u64;
                        if tx.blocking_send(line.clone()).is_err() {
                            break;
                        }
                    }
                    Err(_) => {
                        std::thread::sleep(Duration::from_millis(300));
                    }
                }
            }
        });
    } else {
        if !json_output {
            eprintln!(
                "{} 正在从标准输入(stdin)实时推流到 [{}] (Ctrl+C 停止)...",
                "●".cyan(),
                transport.endpoint_label()
            );
        }
        let c = cancel.clone();
        tokio::spawn(async move {
            let stdin = tokio::io::stdin();
            let mut lines = AsyncBufReader::new(stdin).lines();
            while !c.is_cancelled() {
                match lines.next_line().await {
                    Ok(Some(l)) => {
                        if tx.send(l).await.is_err() {
                            break;
                        }
                    }
                    _ => break,
                }
            }
        });
    }

    pump_lines_to_device(
        transport,
        &label,
        rx,
        flush_ms,
        strip_ansi,
        cancel,
        json_output,
    )
    .await
}

#[allow(clippy::too_many_arguments)]
async fn run_http_stream(
    transport: &dyn DeviceTransport,
    url: String,
    mode: HttpStreamMode,
    method: String,
    headers: Vec<String>,
    body: Option<String>,
    interval_secs: u64,
    json_path: Option<String>,
    label: String,
    flush_ms: u64,
    json_output: bool,
) -> Result<()> {
    let header_map = parse_headers(&headers)?;
    let http_method = reqwest::Method::from_bytes(method.to_ascii_uppercase().as_bytes())
        .map_err(|e| CliError::Config(format!("无效的 HTTP 方法 `{method}`: {e}")))?;

    let mut client_builder = reqwest::Client::builder()
        .default_headers(header_map)
        .connect_timeout(Duration::from_secs(10));
    if url.starts_with("http://127.0.0.1") || url.starts_with("http://localhost") {
        client_builder = client_builder.no_proxy();
    }
    let client = client_builder
        .build()
        .map_err(|e| CliError::Transport {
            transport: "http-stream",
            message: format!("创建 HTTP 客户端失败: {e}"),
        })?;

    if !json_output {
        eprintln!(
            "{} 正在从 {} 拉取 HTTP 流并推送到 [{}] (Ctrl+C 停止)...",
            "●".cyan(),
            url,
            transport.endpoint_label()
        );
    }

    let cancel = CancellationToken::new();
    let cancel_sig = cancel.clone();
    tokio::spawn(async move {
        let _ = tokio::signal::ctrl_c().await;
        cancel_sig.cancel();
    });

    let (tx, rx) = mpsc::channel::<String>(256);
    let c = cancel.clone();

    tokio::spawn(async move {
        let interval = Duration::from_secs(interval_secs.max(1));
        loop {
            if c.is_cancelled() {
                break;
            }
            let mut req = client.request(http_method.clone(), &url);
            if let Some(b) = &body {
                req = req.body(b.clone());
            }

            let resp = tokio::select! {
                _ = c.cancelled() => break,
                r = req.send() => r,
            };

            match resp {
                Ok(resp) => {
                    let content_type = resp
                        .headers()
                        .get(reqwest::header::CONTENT_TYPE)
                        .and_then(|v| v.to_str().ok())
                        .unwrap_or("")
                        .to_ascii_lowercase();

                    let is_streaming = match mode {
                        HttpStreamMode::Stream => true,
                        HttpStreamMode::Poll => false,
                        HttpStreamMode::Auto => {
                            content_type.contains("text/event-stream")
                                || content_type.contains("ndjson")
                                || content_type.contains("stream")
                        }
                    };

                    if is_streaming {
                        let mut stream = resp.bytes_stream();
                        let mut partial = String::new();
                        while !c.is_cancelled() {
                            let next = tokio::select! {
                                _ = c.cancelled() => break,
                                item = stream.next() => item,
                            };
                            let Some(chunk_res) = next else {
                                break;
                            };
                            let Ok(bytes) = chunk_res else {
                                break;
                            };
                            partial.push_str(&String::from_utf8_lossy(&bytes));
                            while let Some(pos) = partial.find('\n') {
                                let raw_line = partial.drain(..=pos).collect::<String>();
                                let trimmed = raw_line.trim();
                                if trimmed.is_empty() || trimmed.starts_with(':') {
                                    continue;
                                }
                                let payload = trimmed
                                    .strip_prefix("data:")
                                    .map(str::trim)
                                    .unwrap_or(trimmed);
                                let formatted = apply_json_path(payload, json_path.as_deref());
                                if tx.send(formatted).await.is_err() {
                                    return;
                                }
                            }
                        }
                        if matches!(mode, HttpStreamMode::Stream) {
                            break;
                        }
                    } else {
                        if let Ok(text) = resp.text().await {
                            let formatted = apply_json_path(text.trim(), json_path.as_deref());
                            for line in formatted.lines() {
                                if tx.send(line.to_string()).await.is_err() {
                                    return;
                                }
                            }
                        }
                        tokio::select! {
                            _ = c.cancelled() => break,
                            _ = tokio::time::sleep(interval) => {}
                        }
                    }
                }
                Err(e) => {
                    let _ = tx.send(format!("[HTTP ERR] {e}")).await;
                    if matches!(mode, HttpStreamMode::Stream) {
                        break;
                    }
                    tokio::select! {
                        _ = c.cancelled() => break,
                        _ = tokio::time::sleep(interval.min(Duration::from_secs(5))) => {}
                    }
                }
            }
        }
    });

    pump_lines_to_device(transport, &label, rx, flush_ms, true, cancel, json_output).await
}

#[allow(clippy::too_many_arguments)]
async fn run_ws_stream(
    transport: &dyn DeviceTransport,
    url: String,
    headers: Vec<String>,
    initial_send: Option<String>,
    json_path: Option<String>,
    label: String,
    reconnect: bool,
    flush_ms: u64,
    json_output: bool,
) -> Result<()> {
    let extra_headers = parse_headers(&headers)?;

    if !json_output {
        eprintln!(
            "{} 正在连接 WebSocket {} 并推流到 [{}] (Ctrl+C 停止)...",
            "●".cyan(),
            url,
            transport.endpoint_label()
        );
    }

    let cancel = CancellationToken::new();
    let cancel_sig = cancel.clone();
    tokio::spawn(async move {
        let _ = tokio::signal::ctrl_c().await;
        cancel_sig.cancel();
    });

    let (tx, rx) = mpsc::channel::<String>(256);
    let c = cancel.clone();

    tokio::spawn(async move {
        let mut backoff = Duration::from_secs(1);
        loop {
            if c.is_cancelled() {
                break;
            }
            let Ok(mut req) = url.as_str().into_client_request() else {
                let _ = tx.send(format!("[WS ERR] invalid url: {url}")).await;
                break;
            };
            for (k, v) in &extra_headers {
                req.headers_mut().insert(k.clone(), v.clone());
            }

            let conn = tokio::select! {
                _ = c.cancelled() => break,
                r = tokio_tungstenite::connect_async(req) => r,
            };

            match conn {
                Ok((mut ws, _)) => {
                    backoff = Duration::from_secs(1);
                    if let Some(msg) = &initial_send {
                        let _ = ws.send(Message::Text(msg.clone().into())).await;
                    }
                    while !c.is_cancelled() {
                        let next = tokio::select! {
                            _ = c.cancelled() => break,
                            m = ws.next() => m,
                        };
                        match next {
                            Some(Ok(Message::Text(txt))) => {
                                let formatted = apply_json_path(&txt, json_path.as_deref());
                                for line in formatted.lines() {
                                    if tx.send(line.to_string()).await.is_err() {
                                        return;
                                    }
                                }
                            }
                            Some(Ok(Message::Ping(p))) => {
                                let _ = ws.send(Message::Pong(p)).await;
                            }
                            Some(Ok(Message::Close(_))) | None => break,
                            Some(Ok(_)) => continue,
                            Some(Err(e)) => {
                                let _ = tx.send(format!("[WS ERR] {e}")).await;
                                break;
                            }
                        }
                    }
                }
                Err(e) => {
                    let _ = tx.send(format!("[WS CONNECT ERR] {e}")).await;
                }
            }

            if !reconnect || c.is_cancelled() {
                break;
            }
            tokio::select! {
                _ = c.cancelled() => break,
                _ = tokio::time::sleep(backoff) => {}
            }
            backoff = (backoff * 2).min(Duration::from_secs(15));
        }
    });

    pump_lines_to_device(transport, &label, rx, flush_ms, true, cancel, json_output).await
}

fn parse_headers(raw: &[String]) -> Result<HeaderMap> {
    let mut map = HeaderMap::new();
    for item in raw {
        let (k, v) = item.split_once(':').ok_or_else(|| {
            CliError::Config(format!("无效请求头 `{item}`，请使用 `Key: Value` 格式"))
        })?;
        let name = HeaderName::from_bytes(k.trim().as_bytes())
            .map_err(|e| CliError::Config(format!("无效请求头名称 `{k}`: {e}")))?;
        let val = HeaderValue::from_str(v.trim())
            .map_err(|e| CliError::Config(format!("无效请求头值 `{v}`: {e}")))?;
        map.insert(name, val);
    }
    Ok(map)
}

/// Extract a dot-separated JSON path (e.g. `data.items.0.price`) if `path` is provided and input is JSON.
pub fn apply_json_path(input: &str, path: Option<&str>) -> String {
    let Some(path) = path else {
        return input.to_string();
    };
    let Ok(val) = serde_json::from_str::<Value>(input) else {
        return input.to_string();
    };

    let mut cursor = &val;
    for seg in path.split('.') {
        if let Some(obj) = cursor.as_object() {
            if let Some(next) = obj.get(seg) {
                cursor = next;
                continue;
            }
        } else if let Some(arr) = cursor.as_array() {
            if let Ok(idx) = seg.parse::<usize>() {
                if let Some(next) = arr.get(idx) {
                    cursor = next;
                    continue;
                }
            }
        }
        return input.to_string();
    }

    match cursor {
        Value::String(s) => s.clone(),
        other => other.to_string(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn json_path_extracts_nested_and_array() {
        let sample = r#"{"data":{"items":[{"price":99.5,"symbol":"BTC"}]}}"#;
        assert_eq!(apply_json_path(sample, Some("data.items.0.symbol")), "BTC");
        assert_eq!(apply_json_path(sample, Some("data.items.0.price")), "99.5");
        assert_eq!(apply_json_path("plain text", Some("data.x")), "plain text");
    }
}
