use std::time::Duration;

use colored::*;

use crate::cli::{GlobalArgs, InfoArgs};
use crate::commands::connect_active_transport;
use crate::error::Result;
use crate::protocol::DeviceInfo;
use crate::ui;

pub async fn run_info(args: InfoArgs, global: &GlobalArgs) -> Result<()> {
    let (_profile, transport) = connect_active_transport(global).await?;

    if let Some(interval_secs) = args.watch {
        let interval = Duration::from_secs(interval_secs.max(1));
        loop {
            let info = transport.get_device_info().await?;
            if global.json {
                println!("{}", serde_json::to_string(&info).unwrap());
            } else {
                // Clear screen & move cursor home for clean watch refresh.
                print!("\x1b[2J\x1b[H");
                println!(
                    "{}  (每 {}s 自动刷新，按 Ctrl+C 退出)",
                    format!("code-buddy 设备实时状态 [{}]", transport.endpoint_label())
                        .bold()
                        .cyan(),
                    interval.as_secs()
                );
                render_device_info(&info, &transport.endpoint_label());
            }
            tokio::select! {
                _ = tokio::signal::ctrl_c() => break,
                _ = tokio::time::sleep(interval) => {}
            }
        }
        return Ok(());
    }

    let info = transport.get_device_info().await?;
    if global.json {
        println!("{}", serde_json::to_string_pretty(&info).unwrap());
    } else {
        render_device_info(&info, &transport.endpoint_label());
    }
    Ok(())
}

pub fn render_device_info(info: &DeviceInfo, endpoint: &str) {
    let fw = &info.firmware;
    let hw = &info.hardware;
    let res = &info.resources;
    let bat = &res.battery;
    let net = &info.network;
    let desks = &info.desktops;

    ui::section("固件与运行环境");
    ui::kv("连接通道", endpoint.cyan());
    ui::kv("应用名称", &fw.app_name);
    ui::kv("固件版本", fw.version.bold());
    ui::kv("ESP-IDF", &fw.idf_version);
    ui::kv("编译时间", &fw.build_time);
    ui::kv("通信协议", format!("v{}", fw.protocol_version));
    ui::kv("当前活动分区", &fw.running_partition);
    ui::kv("已运行时长", ui::format_uptime(fw.uptime_secs));

    ui::section("硬件规格与 MAC 地址");
    ui::kv("主板型号", &hw.board);
    ui::kv(
        "主控芯片",
        format!(
            "{} (rev {}) · {}核 @ {} MHz",
            hw.chip_model, hw.chip_revision, hw.cpu_cores, hw.cpu_freq_mhz
        ),
    );
    ui::kv("Wi-Fi STA MAC", hw.mac_wifi_sta.bold());
    ui::kv("Wi-Fi AP MAC", &hw.mac_wifi_ap);
    ui::kv("蓝牙 BLE MAC", hw.mac_ble.bold());
    ui::kv("芯片 Base MAC", &hw.mac_base);
    ui::kv("Flash 存储", format!("{} MB ({})", hw.flash_mb, hw.flash_mode));
    ui::kv("PSRAM 内存", format!("{} MB ({})", hw.psram_mb, hw.psram_mode));
    ui::kv("显示屏", &hw.display);
    ui::kv(
        "RTC 时钟",
        if hw.rtc_ok {
            format!(
                "{} {}",
                "正常 (PCF8563)".green(),
                hw.rtc_time
                    .as_deref()
                    .map(|t| format!("· {t}"))
                    .unwrap_or_default()
            )
        } else {
            "未检测到".red().to_string()
        },
    );
    ui::kv("音频编解码器", &hw.audio_codec);
    ui::kv(
        "NFC 模块",
        if hw.nfc_ok {
            "正常 (0x55)".green().to_string()
        } else {
            "未就绪".yellow().to_string()
        },
    );
    ui::kv("USB 接口", &hw.usb_interface);

    ui::section("实时资源使用与电池状态");
    ui::kv("CPU 占用", ui::progress_bar(res.cpu_percent, 20));
    ui::kv(
        "内部 SRAM",
        format!(
            "{}  ({} / {} KB, 历史最低剩余 {} KB)",
            ui::progress_bar(res.ram_percent, 20),
            res.ram_used_kb,
            res.ram_total_kb,
            res.ram_min_free_kb
        ),
    );
    ui::kv(
        "外部 PSRAM",
        format!(
            "{}  ({} / {} KB)",
            ui::progress_bar(res.psram_percent, 20),
            res.psram_used_kb,
            res.psram_total_kb
        ),
    );
    ui::kv(
        "Flash 已用",
        format!(
            "{}  ({} / {} KB)",
            ui::progress_bar(res.disk_percent, 20),
            res.disk_used_kb,
            res.disk_total_kb
        ),
    );
    ui::kv(
        "SPIFFS 插件区",
        format!(
            "{}  ({} / {} KB)",
            ui::progress_bar(res.spiffs_percent, 20),
            res.spiffs_used_kb,
            res.spiffs_total_kb
        ),
    );

    let bat_state = if !bat.valid {
        "未检测到电池 / 仅 USB 供电".yellow().to_string()
    } else if bat.full {
        "已充满".green().bold().to_string()
    } else if bat.charging {
        "充电中 ⚡".cyan().bold().to_string()
    } else {
        "电池放电中".normal().to_string()
    };
    let usb_tag = if bat.usb_powered { " · USB 已接入" } else { "" };
    ui::kv(
        "电池状态",
        format!(
            "{}  ({} mV · {}{})",
            ui::battery_bar(bat.percent, 20),
            bat.voltage_mv,
            bat_state,
            usb_tag
        ),
    );

    ui::section("网络与连接状态");
    ui::kv(
        "Wi-Fi",
        if net.wifi_connected {
            format!(
                "{} · SSID={} · IP={} · RSSI={} dBm (CH {})",
                "已连接".green(),
                net.wifi_ssid.as_deref().unwrap_or("-"),
                net.ip.as_deref().unwrap_or("-"),
                net.rssi.map(|r| r.to_string()).unwrap_or_else(|| "-".into()),
                net.channel
                    .map(|c| c.to_string())
                    .unwrap_or_else(|| "-".into())
            )
        } else {
            "未连接".yellow().to_string()
        },
    );
    ui::kv(
        "蓝牙 BLE",
        if !net.ble_enabled {
            "已关闭".dimmed().to_string()
        } else if net.ble_connected {
            format!(
                "{} ({})",
                "已连接".green(),
                net.ble_name.as_deref().unwrap_or("code-buddy")
            )
        } else {
            format!(
                "{} ({})",
                "广播中".cyan(),
                net.ble_name.as_deref().unwrap_or("code-buddy")
            )
        },
    );
    ui::kv(
        "CLI 状态徽标",
        if net.cli_connected {
            ">_ 已连接".green().to_string()
        } else {
            "未激活".dimmed().to_string()
        },
    );

    ui::section(&format!(
        "已安装桌面槽位 ({} / {})",
        desks.slots.len(),
        desks.max_slots
    ));
    for slot in &desks.slots {
        let marker = if slot.slot == desks.active_slot {
            "●".green().bold().to_string()
        } else {
            " ".to_string()
        };
        println!(
            "  {} 桌面 {:<2}  {:<22} {:<18} v{:<8} {}  (CRC 0x{:08X})",
            marker,
            slot.slot,
            slot.name,
            slot.id.dimmed(),
            slot.version,
            ui::format_bytes(slot.package_size as u64),
            slot.crc32
        );
    }
    if desks.active_slot == 0 {
        println!("  {}", "当前显示: 永久负一屏 (系统监控 / 实时文本流)".cyan());
    }
}
