use colored::*;
use serde_json::json;

use crate::cli::{GlobalArgs, WifiAction, WifiArgs};
use crate::commands::connect_active_transport;
use crate::error::Result;
use crate::protocol::{validate_wifi_config, WifiConfigRequest, WifiConfigStatus};
use crate::transport::DeviceTransport;
use crate::ui;

pub async fn run_wifi(args: WifiArgs, global: &GlobalArgs) -> Result<()> {
    let (_profile, transport) = connect_active_transport(global).await?;
    run_wifi_with_transport(transport.as_ref(), args.action, global.json).await
}

pub async fn run_wifi_with_transport(
    transport: &dyn DeviceTransport,
    action: WifiAction,
    json_output: bool,
) -> Result<()> {
    match action {
        WifiAction::Set {
            ssid,
            password,
            open,
            mode,
            interval,
            standby_net,
            no_connect,
        } => {
            let effective_pass = if open {
                String::new()
            } else {
                password.unwrap_or_default()
            };
            let req = WifiConfigRequest {
                ssid,
                password: effective_pass,
                mode,
                refresh_interval_min: interval,
                standby_network: standby_net,
                connect_now: !no_connect,
            };
            validate_wifi_config(&req)?;

            if !json_output {
                println!(
                    "{} 正在通过 [{}] 配置设备 Wi-Fi: {} ...",
                    "●".cyan(),
                    transport.endpoint_label(),
                    req.ssid.bold()
                );
            }

            let status = transport.set_wifi_config(&req).await?;
            if json_output {
                println!("{}", serde_json::to_string_pretty(&status).unwrap());
                return Ok(());
            }

            println!("{} 设备 Wi-Fi 配置已写入 NVS！", "✓".green().bold());
            render_wifi_status(&status);
            Ok(())
        }
        WifiAction::Status => {
            let status = transport.get_wifi_config().await?;
            if json_output {
                println!("{}", serde_json::to_string_pretty(&status).unwrap());
                return Ok(());
            }
            ui::section("设备 Wi-Fi 配置与状态");
            render_wifi_status(&status);
            Ok(())
        }
        WifiAction::Scan => {
            if !json_output {
                println!(
                    "{} 正在请求设备扫描附近 2.4GHz Wi-Fi 热点...",
                    "●".cyan()
                );
            }
            let aps = transport.scan_device_wifi().await?;
            if json_output {
                println!(
                    "{}",
                    serde_json::to_string_pretty(&json!({ "aps": aps })).unwrap()
                );
                return Ok(());
            }

            if aps.is_empty() {
                println!("{}", "未扫描到可用 Wi-Fi 热点。".yellow());
                return Ok(());
            }

            ui::section(&format!("附近 Wi-Fi 热点 ({} 个)", aps.len()));
            println!(
                "  {:<28} {:<10} {:<6} {:<14} {}",
                "SSID".bold(),
                "信号".bold(),
                "信道".bold(),
                "加密方式".bold(),
                "BSSID".bold()
            );
            println!("  {}", "─".repeat(80).dimmed());
            for ap in &aps {
                let rssi_str = format!("{} dBm", ap.rssi);
                let rssi_colored = if ap.rssi >= -60 {
                    rssi_str.green()
                } else if ap.rssi >= -75 {
                    rssi_str.yellow()
                } else {
                    rssi_str.red()
                };
                println!(
                    "  {:<28} {:<10} {:<6} {:<14} {}",
                    ap.ssid,
                    rssi_colored,
                    ap.channel,
                    ap.auth_mode,
                    ap.bssid.as_deref().unwrap_or("-").dimmed()
                );
            }
            Ok(())
        }
        WifiAction::Clear => {
            transport.clear_wifi_config().await?;
            if json_output {
                println!("{}", serde_json::to_string_pretty(&json!({ "cleared": true })).unwrap());
            } else {
                println!(
                    "{} 已清除设备已保存的 Wi-Fi 凭据并断开网络连接。",
                    "✓".green().bold()
                );
            }
            Ok(())
        }
    }
}

fn render_wifi_status(status: &WifiConfigStatus) {
    ui::kv(
        "已配置 SSID",
        if status.configured && !status.ssid.is_empty() {
            status.ssid.bold().to_string()
        } else {
            "未配置".yellow().to_string()
        },
    );
    ui::kv("Wi-Fi 模式", status.mode.to_string());
    ui::kv("定时同步间隔", format!("{} 分钟", status.refresh_interval_min));
    ui::kv(
        "待机联网",
        if status.standby_network {
            "开启"
        } else {
            "关闭"
        },
    );
    ui::kv(
        "当前连接状态",
        if status.connected {
            "已联网".green().bold().to_string()
        } else {
            "未连接".yellow().to_string()
        },
    );
    if let Some(ip) = &status.ip {
        ui::kv("IP 地址", ip.bold());
    }
    if let Some(rssi) = status.rssi {
        ui::kv("信号强度", format!("{rssi} dBm"));
    }
    if let Some(ch) = status.channel {
        ui::kv("信道", ch);
    }
    if let Some(msg) = &status.message {
        ui::kv("设备说明", msg);
    }
}
