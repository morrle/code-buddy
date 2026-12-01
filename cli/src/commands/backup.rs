use std::fs;
use std::path::PathBuf;
use std::sync::Arc;

use chrono::Local;
use colored::*;
use indicatif::{ProgressBar, ProgressStyle};
use serde_json::json;

use crate::cli::{BackupArgs, BackupMode, GlobalArgs};
use crate::commands::{connect_active_transport, resolve_profile};
use crate::error::{CliError, Result};
use crate::protocol::{BackupScope, TransportKind};
use crate::transport::usb::{auto_detect_usb_port, UsbTransport};
use crate::transport::ProgressCallback;
use crate::ui;

pub async fn run_backup(args: BackupArgs, global: &GlobalArgs) -> Result<()> {
    let output_path = args.output.unwrap_or_else(|| {
        let ts = Local::now().format("%Y%m%d_%H%M%S");
        PathBuf::from(format!(
            "code-buddy_backup_{}_{}.bin",
            args.scope.as_str(),
            ts
        ))
    });

    let profile = resolve_profile(global)?;

    // Decide whether to invoke `esptool` directly (supported over USB for flash-level dumps).
    let use_esptool = match args.mode {
        BackupMode::Esptool => true,
        BackupMode::Rpc => false,
        BackupMode::Auto => {
            profile.transport == TransportKind::Usb && args.scope == BackupScope::Full
        }
    };

    let result = if use_esptool {
        if profile.transport != TransportKind::Usb {
            return Err(CliError::Config(
                "`--mode esptool` 仅支持 USB 连接方式，请切换 USB 或改用 `--mode rpc`".into(),
            ));
        }
        let port = match &profile.usb_port {
            Some(p) => p.clone(),
            None => auto_detect_usb_port()?,
        };
        if !global.json {
            println!(
                "{} 正在通过 esptool 备份固件 ({}) -> {}",
                "●".cyan(),
                args.scope.as_str(),
                output_path.display()
            );
        }
        UsbTransport::backup_via_esptool(&port, args.scope, &output_path, args.flash_baud)?
    } else {
        let (_p, transport) = connect_active_transport(global).await?;
        if !global.json {
            if transport.kind() == TransportKind::Ble
                && matches!(args.scope, BackupScope::Full | BackupScope::Running | BackupScope::Assets)
            {
                println!(
                    "{} 提示: BLE 带宽较低，备份数 MB 固件耗时较长；如需高速备份建议使用 Wi-Fi 或 USB。",
                    "!".yellow().bold()
                );
            }
            println!(
                "{} 正在通过 {} 备份固件 ({}) -> {}",
                "●".cyan(),
                transport.endpoint_label(),
                args.scope.as_str(),
                output_path.display()
            );
        }

        let pb = if global.json {
            None
        } else {
            let bar = ProgressBar::new(0);
            bar.set_style(
                ProgressStyle::with_template(
                    "  [{elapsed_precise}] [{bar:32.cyan/blue}] {bytes}/{total_bytes} ({bytes_per_sec}, ETA {eta})",
                )
                .unwrap()
                .progress_chars("█▓░"),
            );
            Some(bar)
        };

        let pb_clone = pb.clone();
        let cb: Option<ProgressCallback> = pb_clone.map(|bar| {
            Arc::new(move |done: u64, total: Option<u64>| {
                if let Some(t) = total {
                    if bar.length().unwrap_or(0) != t {
                        bar.set_length(t);
                    }
                }
                bar.set_position(done);
            }) as ProgressCallback
        });

        let res = transport.backup_firmware(args.scope, &output_path, cb).await?;
        if let Some(bar) = pb {
            bar.finish_and_clear();
        }
        res
    };

    let mut checksum_path = None;
    if !args.no_checksum_file {
        let file_name = output_path
            .file_name()
            .map(|n| n.to_string_lossy().to_string())
            .unwrap_or_else(|| "firmware.bin".into());
        let sha_path = PathBuf::from(format!("{}.sha256", output_path.display()));
        fs::write(&sha_path, format!("{}  {}\n", result.sha256, file_name))?;
        checksum_path = Some(sha_path);
    }

    if global.json {
        println!(
            "{}",
            serde_json::to_string_pretty(&json!({
                "ok": true,
                "scope": args.scope.as_str(),
                "method": result.method,
                "output": output_path,
                "bytes": result.bytes_written,
                "sha256": result.sha256,
                "verified_remote_hash": result.verified_remote_hash,
                "checksum_file": checksum_path,
            }))
            .unwrap()
        );
        return Ok(());
    }

    println!("{} 固件备份完成！", "✓".green().bold());
    ui::kv("备份范围", args.scope.as_str());
    ui::kv("传输方式", &result.method);
    ui::kv("输出文件", output_path.display());
    ui::kv(
        "文件大小",
        format!(
            "{} ({} 字节)",
            ui::format_bytes(result.bytes_written),
            result.bytes_written
        ),
    );
    ui::kv(
        "SHA-256",
        format!(
            "{}{}",
            result.sha256,
            if result.verified_remote_hash {
                " (已与设备端哈希核验一致)".green().to_string()
            } else {
                String::new()
            }
        ),
    );
    if let Some(cp) = checksum_path {
        ui::kv("校验文件", cp.display());
    }
    Ok(())
}
