use std::time::{Duration, Instant};

use chrono::Utc;
use colored::*;
use serde_json::json;

use crate::cli::{ConnectArgs, ConnectTarget, GlobalArgs, ScanArgs, StatusArgs};
use crate::config::{parse_host_port, CliConfig, ConnectionProfile};
use crate::error::Result;
use crate::protocol::{DiscoveredDevice, TransportKind};
use crate::transport::{ble, ble_daemon, open_transport, usb, wifi};
use crate::ui;

pub async fn run_scan(args: ScanArgs, global: &GlobalArgs) -> Result<()> {
    let scan_all = !args.usb && !args.wifi && !args.ble;
    let do_usb = scan_all || args.usb;
    let do_wifi = scan_all || args.wifi;
    let do_ble = scan_all || args.ble;
    let duration = Duration::from_secs(args.duration.max(1));

    if !global.json {
        println!(
            "{} 正在扫描设备 (USB={} Wi-Fi={} BLE={}, 时长 {}s)...",
            "●".cyan(),
            do_usb,
            do_wifi,
            do_ble,
            duration.as_secs()
        );
    }

    let mut found: Vec<DiscoveredDevice> = Vec::new();
    let mut warnings: Vec<String> = Vec::new();

    if do_usb {
        match usb::scan_usb_devices() {
            Ok(list) => found.extend(list),
            Err(e) => warnings.push(format!("USB 扫描失败: {e}")),
        }
    }

    if do_wifi && do_ble {
        let (wifi_res, ble_res) =
            tokio::join!(wifi::scan_wifi_devices(duration), ble::scan_ble_devices(duration));
        match wifi_res {
            Ok(list) => found.extend(list),
            Err(e) => warnings.push(format!("Wi-Fi mDNS 扫描失败: {e}")),
        }
        match ble_res {
            Ok(list) => found.extend(list),
            Err(e) => warnings.push(format!("BLE 扫描失败: {e}")),
        }
    } else if do_wifi {
        match wifi::scan_wifi_devices(duration).await {
            Ok(list) => found.extend(list),
            Err(e) => warnings.push(format!("Wi-Fi mDNS 扫描失败: {e}")),
        }
    } else if do_ble {
        match ble::scan_ble_devices(duration).await {
            Ok(list) => found.extend(list),
            Err(e) => warnings.push(format!("BLE 扫描失败: {e}")),
        }
    }

    if global.json {
        println!(
            "{}",
            serde_json::to_string_pretty(&json!({
                "devices": found,
                "warnings": warnings,
            }))
            .unwrap()
        );
        return Ok(());
    }

    if found.is_empty() {
        println!("\n{}", "未发现可用设备。".yellow());
        println!("  提示: USB 请确认数据线连接；Wi-Fi 可直接使用 `code-buddy connect wifi <IP>`；BLE 请确认设备已开启蓝牙广播。");
    } else {
        ui::section(&format!("发现 {} 个设备", found.len()));
        println!(
            "  {:<6} {:<28} {:<26} {}",
            "方式".bold(),
            "名称".bold(),
            "地址 / 端口".bold(),
            "详情".bold()
        );
        println!("  {}", "─".repeat(92).dimmed());
        for d in &found {
            let tag = if d.recommended {
                format!("{}*", d.transport).green().bold()
            } else {
                d.transport.to_string().normal()
            };
            let rssi = d
                .rssi
                .map(|r| format!(" ({r} dBm)"))
                .unwrap_or_default();
            println!(
                "  {:<6} {:<28} {:<26} {}{}",
                tag, d.name, d.address, d.details, rssi
            );
        }
        println!("\n  {}", "带 * 标记为自动识别的 code-buddy / ESP32-S3 设备。".dimmed());
    }

    for w in warnings {
        eprintln!("{} {}", "警告:".yellow().bold(), w);
    }
    Ok(())
}

pub async fn run_connect(args: ConnectArgs, global: &GlobalArgs) -> Result<()> {
    let mut profile = match args.target {
        ConnectTarget::Usb { port, baud } => {
            let resolved_port = match port {
                Some(p) => p,
                None => usb::auto_detect_usb_port()?,
            };
            ConnectionProfile::usb(resolved_port, Some(baud))
        }
        ConnectTarget::Wifi { host, token } => {
            let (h, port) = parse_host_port(&host);
            ConnectionProfile::wifi(h, port, token.or_else(|| global.token.clone()))
        }
        ConnectTarget::Ble { device } => ConnectionProfile::ble(device),
    };

    if profile.transport != TransportKind::Ble {
        let _ = ble_daemon::shutdown_daemon(false).await;
    }

    let timeout = Duration::from_secs(global.timeout.max(1));
    let mut verified_info = None;

    if !args.no_verify {
        if !global.json {
            println!("{} 正在通过 {} 连接设备...", "●".cyan(), profile.summary());
        }
        let transport = open_transport(&profile, timeout).await?;
        let _ = transport.set_cli_connected(true).await;
        let info = transport.get_device_info().await?;
        profile.device_name = Some(info.firmware.app_name.clone());
        profile.device_mac = Some(info.hardware.mac_wifi_sta.clone());
        verified_info = Some(info);
    }

    profile.connected_at = Some(Utc::now().to_rfc3339());
    let mut cfg = CliConfig::load()?;
    cfg.active = Some(profile.clone());
    let saved_path = cfg.save()?;

    if global.json {
        println!(
            "{}",
            serde_json::to_string_pretty(&json!({
                "connected": true,
                "verified": !args.no_verify,
                "profile": profile,
                "config_path": saved_path,
                "device_info": verified_info,
            }))
            .unwrap()
        );
        return Ok(());
    }

    println!(
        "{} 已连接并保存默认设备: {}",
        "✓".green().bold(),
        profile.summary().bold()
    );
    if let Some(info) = verified_info {
        ui::kv(
            "设备 / 固件",
            format!("{} ({})", info.firmware.app_name, info.firmware.version),
        );
        ui::kv("Wi-Fi MAC", &info.hardware.mac_wifi_sta);
        ui::kv("BLE MAC", &info.hardware.mac_ble);
        ui::kv(
            "电池电量",
            format!(
                "{}% ({} mV{})",
                info.resources.battery.percent,
                info.resources.battery.voltage_mv,
                if info.resources.battery.charging {
                    ", 充电中"
                } else if info.resources.battery.full {
                    ", 已充满"
                } else {
                    ""
                }
            ),
        );
        ui::kv(
            "桌面槽位",
            format!(
                "{} / {}（当前桌面 #{}）",
                info.desktops.slots.len(),
                info.desktops.max_slots,
                info.desktops.active_slot
            ),
        );
    } else {
        println!(
            "  {}",
            "已跳过在线握手 (--no-verify)，后续命令将直接使用该连接配置。".dimmed()
        );
    }
    ui::kv("配置文件", saved_path.display());
    if profile.transport == TransportKind::Ble && !args.no_verify {
        let idle_secs = ble_daemon::configured_idle_secs();
        ui::kv(
            "BLE 保活策略",
            format!(
                "已启用后台持久连接（连续 {} 分钟无交互自动断开，或运行 `code-buddy disconnect` 立即断开）",
                idle_secs / 60
            ),
        );
    }
    Ok(())
}

pub async fn run_disconnect(global: &GlobalArgs) -> Result<()> {
    let mut cfg = CliConfig::load()?;
    let prev = cfg.active.clone();

    if let Some(profile) = &prev {
        if profile.transport == TransportKind::Ble {
            // Stop persistent BLE daemon cleanly (it sends `session.set(false)` and disconnects GATT).
            let stopped = ble_daemon::shutdown_daemon(true).await.unwrap_or(false);
            if !stopped {
                // Daemon already exited after idle timeout; nothing left to disconnect.
            }
        } else {
            let _ = ble_daemon::shutdown_daemon(false).await;
            let timeout = Duration::from_secs(global.timeout.min(5).max(1));
            if let Ok(transport) = open_transport(profile, timeout).await {
                let _ = transport.set_cli_connected(false).await;
            }
        }
    } else {
        let _ = ble_daemon::shutdown_daemon(true).await;
    }
    cfg.clear_active()?;

    if global.json {
        println!(
            "{}",
            serde_json::to_string_pretty(&json!({
                "disconnected": true,
                "previous": prev,
            }))
            .unwrap()
        );
    } else if let Some(p) = prev {
        println!("{} 已断开并清除活动设备配置: {}", "✓".green().bold(), p.summary());
    } else {
        println!("{}", "当前没有已保存的活动连接。".dimmed());
    }
    Ok(())
}

pub async fn run_status(args: StatusArgs, global: &GlobalArgs) -> Result<()> {
    if let Some(interval_secs) = args.watch {
        let interval = Duration::from_secs(interval_secs.max(1));
        loop {
            if !global.json {
                print!("\x1b[2J\x1b[H");
                println!(
                    "{}  (每 {}s 自动刷新，按 Ctrl+C 退出)",
                    "code-buddy 连接状态监控".bold().cyan(),
                    interval.as_secs()
                );
            }
            print_status_once(global).await?;
            tokio::select! {
                _ = tokio::signal::ctrl_c() => break,
                _ = tokio::time::sleep(interval) => {}
            }
        }
        return Ok(());
    }
    print_status_once(global).await
}

async fn print_status_once(global: &GlobalArgs) -> Result<()> {
    let cfg = CliConfig::load()?;
    let active_profile = match crate::commands::resolve_profile(global) {
        Ok(p) => Some(p),
        Err(_) => cfg.active.clone(),
    };

    let Some(profile) = active_profile else {
        if global.json {
            println!(
                "{}",
                serde_json::to_string_pretty(&json!({ "connected": false, "online": false }))
                    .unwrap()
            );
        } else {
            println!(
                "{}",
                "当前未连接任何设备。请运行 `code-buddy connect <usb|wifi|ble>`。".yellow()
            );
        }
        return Ok(());
    };

    let timeout = if profile.transport == TransportKind::Ble {
        Duration::from_secs(global.timeout.min(8).max(1))
    } else {
        Duration::from_secs(global.timeout.min(5).max(1))
    };
    let total_started = Instant::now();
    let (reachable, rtt_ms, total_ms, probe_error) = match open_transport(&profile, timeout).await {
        Ok(t) => {
            let rpc_started = Instant::now();
            match t.get_device_info().await {
                Ok(info) => (
                    Some(info),
                    Some(rpc_started.elapsed().as_millis() as u64),
                    Some(total_started.elapsed().as_millis() as u64),
                    None,
                ),
                Err(e) => (None, None, None, Some(e.to_string())),
            }
        }
        Err(e) => (None, None, None, Some(e.to_string())),
    };

    let ble_session = if profile.transport == TransportKind::Ble {
        ble_daemon::query_daemon_status().await
    } else {
        None
    };

    if global.json {
        println!(
            "{}",
            serde_json::to_string_pretty(&json!({
                "connected": true,
                "online": reachable.is_some(),
                "rtt_ms": rtt_ms,
                "total_ms": total_ms,
                "profile": profile,
                "ble_session": ble_session,
                "error": probe_error,
                "network": reachable.as_ref().map(|i| &i.network),
                "battery": reachable.as_ref().map(|i| &i.resources.battery),
                "firmware_version": reachable.as_ref().map(|i| &i.firmware.version),
            }))
            .unwrap()
        );
        return Ok(());
    }

    ui::section("CLI 连接状态");
    ui::kv("连接通道", profile.summary().bold());
    if let Some(name) = &profile.device_name {
        ui::kv("设备名称", name);
    }
    if let Some(mac) = &profile.device_mac {
        ui::kv("记录 MAC", mac);
    }
    if let Some(at) = &profile.connected_at {
        ui::kv("配置时间", at);
    }
    if let Some(sess) = &ble_session {
        let extra = if sess.active_log_clients > 0 {
            format!(" · {} 个日志流活跃", sess.active_log_clients)
        } else {
            format!(
                " · 空闲 {}s/{}s 后自动断开",
                sess.idle_remaining_secs, sess.idle_timeout_secs
            )
        };
        ui::kv(
            "BLE 持久会话",
            format!(
                "{} (PID {}{extra})",
                "活跃保活中".green().bold(),
                sess.pid
            ),
        );
    }

    if let Some(info) = reachable {
        let rtt = match (rtt_ms, total_ms) {
            (Some(rpc), Some(tot)) if tot > rpc + 120 => {
                format!(" · 延迟 {rpc} ms (冷建连总耗时 {tot} ms)")
            }
            (Some(rpc), _) => format!(" · 延迟 {rpc} ms"),
            _ => String::new(),
        };
        ui::kv("链路状态", format!("{}{rtt}", "在线 ✓".green().bold()));

        ui::section("设备端网络连接与摘要");
        let net = &info.network;
        ui::kv(
            "设备 Wi-Fi",
            if net.wifi_connected {
                format!(
                    "{} · SSID={} · IP={} · {} dBm (CH {})",
                    "已联网".green().bold(),
                    net.wifi_ssid.as_deref().unwrap_or("-"),
                    net.ip.as_deref().unwrap_or("-"),
                    net.rssi
                        .map(|r| r.to_string())
                        .unwrap_or_else(|| "-".into()),
                    net.channel
                        .map(|c| c.to_string())
                        .unwrap_or_else(|| "-".into()),
                )
            } else {
                "未联网".yellow().to_string()
            },
        );
        ui::kv(
            "设备 BLE",
            if !net.ble_enabled {
                "已关闭".dimmed().to_string()
            } else if net.ble_connected {
                format!(
                    "{} ({}, MAC {})",
                    "已连接".green().bold(),
                    net.ble_name.as_deref().unwrap_or("code-buddy"),
                    info.hardware.mac_ble
                )
            } else {
                format!(
                    "{} ({}, MAC {})",
                    "广播中".cyan(),
                    net.ble_name.as_deref().unwrap_or("code-buddy"),
                    info.hardware.mac_ble
                )
            },
        );
        ui::kv(
            "CLI 徽标",
            if net.cli_connected {
                ">_ 已激活".green().to_string()
            } else {
                "未激活".dimmed().to_string()
            },
        );
        ui::kv(
            "固件 / 电量",
            format!(
                "{} · 电量 {}% ({} mV{})",
                info.firmware.version,
                info.resources.battery.percent,
                info.resources.battery.voltage_mv,
                if info.resources.battery.charging {
                    ", 充电中 ⚡"
                } else if info.resources.battery.full {
                    ", 已充满"
                } else {
                    ""
                }
            ),
        );
    } else {
        ui::kv("链路状态", "离线 / 不可达".red().bold());
        if let Some(err) = probe_error {
            ui::kv("诊断信息", err.dimmed());
        }
    }
    Ok(())
}
