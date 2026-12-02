use std::fs::File;
use std::io::Write;
use std::path::{Path, PathBuf};
use std::sync::Mutex;

use async_trait::async_trait;
use futures_util::{SinkExt, StreamExt};
use sha2::{Digest, Sha256};
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::net::TcpListener;
use tokio::sync::mpsc;
use tokio_tungstenite::tungstenite::Message;
use tokio_util::sync::CancellationToken;

use code_buddy::cli::{HttpStreamMode, LocationAction, StreamSource, WifiAction};
use code_buddy::commands::desktop::{run_import_with_transport, run_remove_with_transport};
use code_buddy::commands::info::render_device_info;
use code_buddy::commands::location::run_location_with_transport;
use code_buddy::commands::power::run_power_with_transport;
use code_buddy::commands::refresh::run_refresh_with_transport;
use code_buddy::commands::stream::run_stream_with_transport;
use code_buddy::commands::wifi::run_wifi_with_transport;
use code_buddy::error::{CliError, Result};
use code_buddy::n4p::{parse_and_validate, DesktopImportPlan};
use code_buddy::protocol::{
    WeatherConfigRequest, WeatherConfigStatus,
    BackupScope, BatteryInfo, DesktopImportResult, DesktopSlotInfo, DesktopSummary, DeviceInfo,
    FirmwareInfo, HardwareInfo, LocationConfig, LocationSetRequest, LogLine, NetworkStatus,
    PowerAck, PowerAction, RefreshResult, RefreshTarget, ResourceUsage, TransportKind, WifiApInfo,
    WifiConfigRequest, WifiConfigStatus, WifiMode,
};
use code_buddy::transport::{BackupTransferResult, DeviceTransport, ProgressCallback};

struct MockDeviceState {
    cli_connected: bool,
    slots: Vec<DesktopSlotInfo>,
    pushed_chunks: Vec<(String, String)>,
    stream_cleared: bool,
    firmware_blob: Vec<u8>,
    last_power_action: Option<PowerAction>,
    wifi_config: WifiConfigStatus,
    location: LocationConfig,
    refresh_count: u32,
}

struct MockTransport {
    kind: TransportKind,
    state: Mutex<MockDeviceState>,
}

impl MockTransport {
    fn new(kind: TransportKind) -> Self {
        Self {
            kind,
            state: Mutex::new(MockDeviceState {
                cli_connected: false,
                slots: vec![
                    DesktopSlotInfo {
                        slot: 1,
                        id: "desktop1_weather".into(),
                        name: "桌面 1 天气".into(),
                        version: "1.0.0".into(),
                        crc32: 0x11223344,
                        package_size: 3500,
                    },
                    DesktopSlotInfo {
                        slot: 2,
                        id: "desktop2_todo".into(),
                        name: "桌面 2 待办".into(),
                        version: "1.0.0".into(),
                        crc32: 0x55667788,
                        package_size: 2100,
                    },
                ],
                pushed_chunks: Vec::new(),
                stream_cleared: false,
                firmware_blob: vec![0xE9; 8192],
                last_power_action: None,
                wifi_config: WifiConfigStatus {
                    configured: true,
                    ssid: "CodeBuddy-5G".into(),
                    mode: WifiMode::OnDemand,
                    refresh_interval_min: 30,
                    standby_network: false,
                    connected: true,
                    ip: Some("192.168.1.42".into()),
                    rssi: Some(-54),
                    channel: Some(6),
                    message: None,
                },
                location: LocationConfig {
                    name: "广州越秀".into(),
                    latitude: 23.1291,
                    longitude: 113.2644,
                },
                refresh_count: 0,
            }),
        }
    }
}

#[async_trait]
impl DeviceTransport for MockTransport {
    fn kind(&self) -> TransportKind {
        self.kind
    }

    fn endpoint_label(&self) -> String {
        format!("mock://{}", self.kind)
    }

    async fn set_cli_connected(&self, connected: bool) -> Result<()> {
        self.state.lock().unwrap().cli_connected = connected;
        Ok(())
    }

    async fn get_device_info(&self) -> Result<DeviceInfo> {
        let st = self.state.lock().unwrap();
        Ok(DeviceInfo {
            firmware: FirmwareInfo {
                app_name: "Zectrix NOTE4 Dashboard".into(),
                version: "v0.5.0".into(),
                idf_version: "v5.5.0".into(),
                build_time: "Dec 01 2026 16:00:00".into(),
                protocol_version: "1.0".into(),
                running_partition: "ota_0".into(),
                uptime_secs: 93784,
            },
            hardware: HardwareInfo {
                board: "Zectrix Note 4".into(),
                chip_model: "ESP32-S3".into(),
                chip_revision: "v0.2".into(),
                cpu_cores: 2,
                cpu_freq_mhz: 240,
                mac_wifi_sta: "AA:BB:CC:DD:EE:01".into(),
                mac_wifi_ap: "AA:BB:CC:DD:EE:02".into(),
                mac_ble: "AA:BB:CC:DD:EE:03".into(),
                mac_base: "AA:BB:CC:DD:EE:01".into(),
                flash_mb: 16,
                flash_mode: "DIO 80 MHz".into(),
                psram_mb: 8,
                psram_mode: "Octal 80 MHz".into(),
                display: "4.2\" 400x300 SSD2683 E-Paper".into(),
                rtc_ok: true,
                rtc_time: Some("2026-12-01 16:30:00".into()),
                audio_codec: "ES8311".into(),
                nfc_ok: true,
                usb_interface: "USB-Serial/JTAG (0x303A:0x1001)".into(),
            },
            resources: ResourceUsage {
                cpu_percent: 18,
                ram_used_kb: 142,
                ram_total_kb: 320,
                ram_min_free_kb: 112,
                ram_percent: 44,
                psram_used_kb: 512,
                psram_total_kb: 8192,
                psram_percent: 6,
                disk_used_kb: 1850,
                disk_total_kb: 16384,
                disk_percent: 11,
                spiffs_used_kb: 32,
                spiffs_total_kb: 5888,
                spiffs_percent: 1,
                battery: BatteryInfo {
                    valid: true,
                    percent: 86,
                    voltage_mv: 4072,
                    charging: true,
                    full: false,
                    usb_powered: true,
                },
            },
            network: NetworkStatus {
                wifi_connected: true,
                wifi_ssid: Some("CodeBuddy-5G".into()),
                ip: Some("192.168.1.42".into()),
                rssi: Some(-54),
                channel: Some(6),
                ble_enabled: true,
                ble_name: Some("code-buddy-EE03".into()),
                ble_connected: false,
                cli_connected: st.cli_connected,
            },
            desktops: DesktopSummary {
                max_slots: 8,
                active_slot: 1,
                slots: st.slots.clone(),
            },
        })
    }

    async fn list_desktops(&self) -> Result<Vec<DesktopSlotInfo>> {
        Ok(self.state.lock().unwrap().slots.clone())
    }

    async fn upload_desktop(
        &self,
        plan: DesktopImportPlan,
        pkg_bytes: &[u8],
        on_progress: Option<ProgressCallback>,
    ) -> Result<DesktopImportResult> {
        let pkg = parse_and_validate(pkg_bytes)?;
        if let Some(cb) = on_progress {
            cb(pkg_bytes.len() as u64, Some(pkg_bytes.len() as u64));
        }

        let mut st = self.state.lock().unwrap();
        let entry = DesktopSlotInfo {
            slot: plan.slot_1based(),
            id: pkg.plugin_id.clone(),
            name: pkg.name.clone(),
            version: pkg.version.clone(),
            crc32: pkg.payload_crc32,
            package_size: pkg.package_size,
        };

        if plan.is_replace() {
            st.slots[plan.slot_0based()] = entry;
        } else {
            st.slots.push(entry);
        }

        Ok(DesktopImportResult {
            slot: plan.slot_1based(),
            replaced: plan.is_replace(),
            id: pkg.plugin_id,
            name: pkg.name,
            version: pkg.version,
            crc32: pkg.payload_crc32,
            package_size: pkg.package_size,
        })
    }

    async fn remove_desktop(&self, slot_1based: usize) -> Result<()> {
        let mut st = self.state.lock().unwrap();
        st.slots.remove(slot_1based - 1);
        for (i, s) in st.slots.iter_mut().enumerate() {
            s.slot = i + 1;
        }
        Ok(())
    }

    async fn push_desktop_data(&self, payload: &serde_json::Value) -> Result<serde_json::Value> {
        let cnt = payload
            .get("items")
            .and_then(|v| v.as_array())
            .map(|a| a.len())
            .unwrap_or(0);
        Ok(serde_json::json!({
            "ok": true,
            "slot": 2,
            "plugin_id": payload.get("plugin_id").and_then(|v| v.as_str()).unwrap_or("desktop2_agent"),
            "item_count": cnt,
        }))
    }

    async fn backup_firmware(
        &self,
        _scope: BackupScope,
        output_path: &Path,
        on_progress: Option<ProgressCallback>,
    ) -> Result<BackupTransferResult> {
        let blob = self.state.lock().unwrap().firmware_blob.clone();
        let mut f = File::create(output_path)?;
        f.write_all(&blob)?;
        f.flush()?;
        if let Some(cb) = on_progress {
            cb(blob.len() as u64, Some(blob.len() as u64));
        }
        let sha = hex::encode(Sha256::digest(&blob));
        Ok(BackupTransferResult {
            bytes_written: blob.len() as u64,
            sha256: sha,
            verified_remote_hash: true,
            method: "mock".into(),
        })
    }

    async fn stream_logs(
        &self,
        _tail_lines: usize,
        tx: mpsc::Sender<LogLine>,
        _cancel: CancellationToken,
    ) -> Result<()> {
        let _ = tx
            .send(LogLine::parse_espidf("I (1000) note4_app: Ready"))
            .await;
        Ok(())
    }

    async fn push_text_stream(&self, source_label: &str, text: &str) -> Result<()> {
        let mut st = self.state.lock().unwrap();
        st.pushed_chunks
            .push((source_label.to_string(), text.to_string()));
        st.stream_cleared = false;
        Ok(())
    }

    async fn clear_text_stream(&self) -> Result<()> {
        let mut st = self.state.lock().unwrap();
        st.pushed_chunks.clear();
        st.stream_cleared = true;
        Ok(())
    }

    async fn power_control(&self, action: PowerAction, delay_ms: u32) -> Result<PowerAck> {
        self.state.lock().unwrap().last_power_action = Some(action);
        Ok(PowerAck {
            accepted: true,
            action: action.as_str().to_string(),
            delay_ms,
        })
    }

    async fn set_wifi_config(&self, req: &WifiConfigRequest) -> Result<WifiConfigStatus> {
        let mut st = self.state.lock().unwrap();
        st.wifi_config.configured = true;
        st.wifi_config.ssid = req.ssid.clone();
        if let Some(m) = req.mode {
            st.wifi_config.mode = m;
        }
        if let Some(iv) = req.refresh_interval_min {
            st.wifi_config.refresh_interval_min = iv;
        }
        if let Some(sb) = req.standby_network {
            st.wifi_config.standby_network = sb;
        }
        st.wifi_config.connected = req.connect_now && st.wifi_config.mode != WifiMode::Offline;
        st.wifi_config.ip = if st.wifi_config.connected {
            Some("192.168.1.99".into())
        } else {
            None
        };
        Ok(st.wifi_config.clone())
    }

    async fn get_wifi_config(&self) -> Result<WifiConfigStatus> {
        Ok(self.state.lock().unwrap().wifi_config.clone())
    }

    async fn scan_device_wifi(&self) -> Result<Vec<WifiApInfo>> {
        Ok(vec![WifiApInfo {
            ssid: "Office-2.4G".into(),
            bssid: Some("11:22:33:44:55:66".into()),
            rssi: -48,
            channel: 1,
            auth_mode: "WPA2_PSK".into(),
        }])
    }

    async fn clear_wifi_config(&self) -> Result<()> {
        let mut st = self.state.lock().unwrap();
        st.wifi_config.configured = false;
        st.wifi_config.ssid.clear();
        st.wifi_config.connected = false;
        st.wifi_config.ip = None;
        Ok(())
    }

    async fn set_location(&self, req: &LocationSetRequest) -> Result<LocationConfig> {
        let mut st = self.state.lock().unwrap();
        st.location = LocationConfig {
            name: req.name.clone(),
            latitude: req.latitude,
            longitude: req.longitude,
        };
        if req.refresh_now {
            st.refresh_count += 1;
        }
        Ok(st.location.clone())
    }

    async fn get_location(&self) -> Result<LocationConfig> {
        Ok(self.state.lock().unwrap().location.clone())
    }

    async fn set_weather_config(&self, req: &WeatherConfigRequest) -> Result<WeatherConfigStatus> {
        let activated = !req.api_host.is_empty()
            && !req.developer_id.is_empty()
            && !req.project_id.is_empty()
            && !req.key_id.is_empty()
            && req.private_key_hex.len() == 64;
        Ok(WeatherConfigStatus {
            provider: "qweather".into(),
            auth_mode: Some("jwt".into()),
            activated,
            api_host: Some(req.api_host.clone()),
            developer_id: Some(req.developer_id.clone()),
            project_id: Some(req.project_id.clone()),
            key_id: Some(req.key_id.clone()),
            has_private_key: !req.private_key_hex.is_empty(),
            public_key_fingerprint: Some("d75a9801..f707511a".into()),
            message: Some("QWeather JWT activated".into()),
        })
    }

    async fn get_weather_config(&self) -> Result<WeatherConfigStatus> {
        Ok(WeatherConfigStatus {
            provider: "qweather".into(),
            auth_mode: Some("jwt".into()),
            activated: false,
            api_host: None,
            developer_id: None,
            project_id: None,
            key_id: None,
            has_private_key: false,
            public_key_fingerprint: None,
            message: None,
        })
    }

    async fn clear_weather_config(&self) -> Result<WeatherConfigStatus> {
        Ok(WeatherConfigStatus {
            provider: "qweather".into(),
            auth_mode: Some("jwt".into()),
            activated: false,
            api_host: None,
            developer_id: None,
            project_id: None,
            key_id: None,
            has_private_key: false,
            public_key_fingerprint: None,
            message: Some("QWeather JWT credentials cleared".into()),
        })
    }

    async fn refresh_network(
        &self,
        target: RefreshTarget,
        render_screen: bool,
    ) -> Result<RefreshResult> {
        let mut st = self.state.lock().unwrap();
        st.refresh_count += 1;
        Ok(RefreshResult {
            status: "ok".into(),
            target: target.as_str().into(),
            duration_ms: 820,
            synced_providers: vec!["time_sync".into(), "open_meteo_weather".into()],
            time_synced: true,
            local_time: Some("2026-12-01 17:10:00".into()),
            weather_summary: Some(format!("{} 24°C 晴", st.location.name)),
            screen_refreshed: render_screen,
            message: None,
        })
    }
}

fn repo_desktop1_n4p() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../plugins/dist/desktop1_weather.n4p")
}

#[tokio::test]
async fn desktop_import_replace_append_and_reject_skip() {
    let transport = MockTransport::new(TransportKind::Wifi);
    let n4p = repo_desktop1_n4p();
    assert!(n4p.exists(), "expected real desktop1_weather.n4p in repo");

    // Currently has Desktop 1 and Desktop 2 -> pushing Desktop 5 MUST FAIL!
    let err = run_import_with_transport(&transport, &n4p, Some(5), false, true)
        .await
        .unwrap_err();
    assert!(
        matches!(
            err,
            CliError::SlotSkipNotAllowed {
                requested: 5,
                existing_count: 2,
                next_slot: 3
            }
        ),
        "unexpected error: {err:?}"
    );

    // Pushing Desktop 0 (Minus-One screen) MUST FAIL!
    let err0 = run_import_with_transport(&transport, &n4p, Some(0), false, true)
        .await
        .unwrap_err();
    assert!(matches!(err0, CliError::InvalidSlotZero));

    // Replacing existing Desktop 2 MUST SUCCEED!
    run_import_with_transport(&transport, &n4p, Some(2), false, true)
        .await
        .unwrap();
    let slots = transport.list_desktops().await.unwrap();
    assert_eq!(slots.len(), 2);
    assert_eq!(slots[1].slot, 2);
    assert_eq!(slots[1].id, "desktop1_weather");

    // Appending without --slot MUST add Desktop 3!
    run_import_with_transport(&transport, &n4p, None, false, true)
        .await
        .unwrap();
    let slots = transport.list_desktops().await.unwrap();
    assert_eq!(slots.len(), 3);
    assert_eq!(slots[2].slot, 3);

    // Removing Desktop 2 shifts Desktop 3 -> Desktop 2.
    run_remove_with_transport(&transport, 2, true).await.unwrap();
    let slots = transport.list_desktops().await.unwrap();
    assert_eq!(slots.len(), 2);
    assert_eq!(slots[1].slot, 2);
}

#[tokio::test]
async fn device_info_and_backup_roundtrip() {
    let transport = MockTransport::new(TransportKind::Ble);
    let info = transport.get_device_info().await.unwrap();
    assert_eq!(info.hardware.mac_wifi_sta, "AA:BB:CC:DD:EE:01");
    assert_eq!(info.hardware.mac_ble, "AA:BB:CC:DD:EE:03");
    assert_eq!(info.resources.battery.percent, 86);
    assert_eq!(info.resources.battery.voltage_mv, 4072);
    render_device_info(&info, &transport.endpoint_label());

    let dir = tempfile::tempdir().unwrap();
    let out = dir.path().join("fw_backup.bin");
    let res = transport
        .backup_firmware(BackupScope::Running, &out, None)
        .await
        .unwrap();
    assert_eq!(res.bytes_written, 8192);
    assert!(res.verified_remote_hash);
    assert_eq!(std::fs::metadata(&out).unwrap().len(), 8192);
}

#[tokio::test]
async fn stream_text_exec_http_and_websocket_to_device() {
    let transport = MockTransport::new(TransportKind::Usb);

    // 1. Direct text push + ANSI sanitization
    run_stream_with_transport(
        &transport,
        StreamSource::Text {
            message: "\x1b[32mBuild OK\x1b[0m".into(),
            label: "CI".into(),
        },
        true,
    )
    .await
    .unwrap();
    {
        let st = transport.state.lock().unwrap();
        assert!(st.cli_connected);
        assert_eq!(st.pushed_chunks.len(), 1);
        assert_eq!(st.pushed_chunks[0].0, "CI");
        assert_eq!(st.pushed_chunks[0].1, "Build OK\n");
    }

    // 2. Log stream via --exec
    run_stream_with_transport(
        &transport,
        StreamSource::Log {
            file: None,
            exec: Some("echo hello-from-exec".into()),
            label: "EXEC".into(),
            from_start: false,
            flush_ms: 50,
            keep_ansi: false,
        },
        true,
    )
    .await
    .unwrap();
    {
        let st = transport.state.lock().unwrap();
        assert!(st
            .pushed_chunks
            .iter()
            .any(|(lbl, txt)| lbl == "EXEC" && txt.contains("hello-from-exec")));
    }

    // 3. HTTP SSE stream from a local mock TCP server
    let http_listener = TcpListener::bind("127.0.0.1:0").await.unwrap();
    let http_addr = http_listener.local_addr().unwrap();
    tokio::spawn(async move {
        if let Ok((mut sock, _)) = http_listener.accept().await {
            let mut req_buf = [0u8; 1024];
            let _ = sock.read(&mut req_buf).await;
            let response = concat!(
                "HTTP/1.1 200 OK\r\n",
                "Content-Type: text/event-stream\r\n",
                "Connection: close\r\n\r\n",
                "data: {\"msg\":\"http-sse-ok\"}\n\n"
            );
            let _ = sock.write_all(response.as_bytes()).await;
            let _ = sock.shutdown().await;
        }
    });

    run_stream_with_transport(
        &transport,
        StreamSource::Http {
            url: format!("http://{http_addr}/events"),
            mode: HttpStreamMode::Stream,
            method: "GET".into(),
            headers: vec![],
            body: None,
            interval: 1,
            json_path: Some("msg".into()),
            label: "HTTP-SSE".into(),
            flush_ms: 50,
        },
        true,
    )
    .await
    .unwrap();
    {
        let st = transport.state.lock().unwrap();
        assert!(
            st.pushed_chunks
                .iter()
                .any(|(lbl, txt)| lbl == "HTTP-SSE" && txt.contains("http-sse-ok")),
            "expected HTTP-SSE chunk, got: {:?}",
            st.pushed_chunks
        );
    }

    // 4. WebSocket stream from a local mock WS server
    let ws_listener = TcpListener::bind("127.0.0.1:0").await.unwrap();
    let ws_addr = ws_listener.local_addr().unwrap();
    tokio::spawn(async move {
        if let Ok((stream, _)) = ws_listener.accept().await {
            if let Ok(mut ws) = tokio_tungstenite::accept_async(stream).await {
                let _ = ws.next().await; // consume optional subscribe message
                let _ = ws
                    .send(Message::Text(r#"{"event":{"text":"ws-frame-ok"}}"#.into()))
                    .await;
                let _ = ws.close(None).await;
            }
        }
    });

    run_stream_with_transport(
        &transport,
        StreamSource::Ws {
            url: format!("ws://{ws_addr}/ws"),
            headers: vec![],
            send: Some(r#"{"op":"sub"}"#.into()),
            json_path: Some("event.text".into()),
            label: "WS-LIVE".into(),
            reconnect: false,
            flush_ms: 50,
        },
        true,
    )
    .await
    .unwrap();
    {
        let st = transport.state.lock().unwrap();
        assert!(st
            .pushed_chunks
            .iter()
            .any(|(lbl, txt)| lbl == "WS-LIVE" && txt.contains("ws-frame-ok")));
    }

    // 5. Clear stream
    run_stream_with_transport(&transport, StreamSource::Clear, true)
        .await
        .unwrap();
    assert!(transport.state.lock().unwrap().stream_cleared);
}

#[tokio::test]
async fn power_wifi_location_and_refresh_commands() {
    let transport = MockTransport::new(TransportKind::Usb);

    // 1. Configure Wi-Fi credentials & verify state
    run_wifi_with_transport(
        &transport,
        WifiAction::Set {
            ssid: "LabWiFi".into(),
            password: Some("pass123456".into()),
            open: false,
            mode: Some(WifiMode::AlwaysOn),
            interval: Some(15),
            standby_net: Some(true),
            no_connect: false,
        },
        true,
    )
    .await
    .unwrap();
    let w = transport.get_wifi_config().await.unwrap();
    assert_eq!(w.ssid, "LabWiFi");
    assert_eq!(w.mode, WifiMode::AlwaysOn);
    assert_eq!(w.refresh_interval_min, 15);
    assert!(w.connected);
    assert_eq!(w.ip.as_deref(), Some("192.168.1.99"));

    // Scan & clear Wi-Fi
    run_wifi_with_transport(&transport, WifiAction::Scan, true)
        .await
        .unwrap();
    run_wifi_with_transport(&transport, WifiAction::Clear, true)
        .await
        .unwrap();
    assert!(!transport.get_wifi_config().await.unwrap().configured);

    // 2. Configure weather location (built-in offline lookup + explicit coordinates)
    run_location_with_transport(
        &transport,
        LocationAction::Set {
            name: "上海徐汇".into(),
            lat: None,
            lon: None,
            no_sync: false,
        },
        true,
    )
    .await
    .unwrap();
    let loc = transport.get_location().await.unwrap();
    assert_eq!(loc.name, "上海徐汇");
    assert!((loc.latitude - 31.1885).abs() < 0.01);
    assert_eq!(transport.state.lock().unwrap().refresh_count, 1);

    run_location_with_transport(
        &transport,
        LocationAction::Set {
            name: "深圳南山".into(),
            lat: Some(22.5333),
            lon: Some(113.9304),
            no_sync: true,
        },
        true,
    )
    .await
    .unwrap();
    let loc2 = transport.get_location().await.unwrap();
    assert_eq!(loc2.name, "深圳南山");
    assert_eq!(transport.state.lock().unwrap().refresh_count, 1);

    // 3. Trigger immediate network refresh
    run_refresh_with_transport(&transport, RefreshTarget::All, true, true)
        .await
        .unwrap();
    assert_eq!(transport.state.lock().unwrap().refresh_count, 2);

    // 4. Reboot & Shutdown power controls
    run_power_with_transport(&transport, PowerAction::Reboot, 200, true)
        .await
        .unwrap();
    assert_eq!(
        transport.state.lock().unwrap().last_power_action,
        Some(PowerAction::Reboot)
    );
    run_power_with_transport(&transport, PowerAction::Shutdown, 200, true)
        .await
        .unwrap();
    assert_eq!(
        transport.state.lock().unwrap().last_power_action,
        Some(PowerAction::Shutdown)
    );
}
