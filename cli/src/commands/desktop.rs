use std::path::Path;
use std::sync::Arc;

use colored::*;
use indicatif::{ProgressBar, ProgressStyle};
use serde_json::json;

use crate::cli::{DesktopAction, DesktopArgs, GlobalArgs};
use crate::commands::connect_active_transport;
use crate::error::{CliError, Result};
use crate::n4p::{load_package_from_path, plan_desktop_import, DesktopImportPlan, MAX_DESKTOP_SLOTS};
use crate::protocol::DesktopImportResult;
use crate::transport::{DeviceTransport, ProgressCallback};
use crate::ui;

pub async fn run_desktop(args: DesktopArgs, global: &GlobalArgs) -> Result<()> {
    match args.action {
        DesktopAction::Inspect { path } => run_inspect(&path, global),
        DesktopAction::List => run_list(global).await,
        DesktopAction::Import {
            path,
            slot,
            dry_run,
        } => {
            let (_profile, transport) = connect_active_transport(global).await?;
            run_import_with_transport(transport.as_ref(), &path, slot, dry_run, global.json).await
        }
        DesktopAction::Remove { slot } => {
            let (_profile, transport) = connect_active_transport(global).await?;
            run_remove_with_transport(transport.as_ref(), slot, global.json).await
        }
    }
}

fn run_inspect(path: &Path, global: &GlobalArgs) -> Result<()> {
    let pkg = load_package_from_path(path)?;
    if global.json {
        println!("{}", serde_json::to_string_pretty(&pkg).unwrap());
        return Ok(());
    }

    println!("{} 插件包校验通过！", "✓".green().bold());
    ui::kv("来源路径", path.display());
    ui::kv("插件 ID", pkg.plugin_id.bold());
    ui::kv("桌面名称", &pkg.name);
    ui::kv("版本", &pkg.version);
    if let Some(author) = &pkg.author {
        ui::kv("作者", author);
    }
    ui::kv(
        "格式 / API",
        format!("N4P v{} / Runtime API v{}", pkg.format_version, pkg.min_api_version),
    );
    ui::kv(
        "包大小",
        format!(
            "{} ({} 字节)",
            ui::format_bytes(pkg.package_size as u64),
            pkg.package_size
        ),
    );
    ui::kv("IEEE CRC32", format!("0x{:08X}", pkg.payload_crc32));
    ui::kv("内嵌图标数", pkg.assets.len());
    for a in &pkg.assets {
        println!(
            "    - {} ({}x{}, {} 字节)",
            a.name, a.width, a.height, a.byte_len
        );
    }
    Ok(())
}

async fn run_list(global: &GlobalArgs) -> Result<()> {
    let (_profile, transport) = connect_active_transport(global).await?;
    let slots = transport.list_desktops().await?;

    if global.json {
        println!(
            "{}",
            serde_json::to_string_pretty(&json!({
                "max_slots": MAX_DESKTOP_SLOTS,
                "count": slots.len(),
                "slots": slots,
            }))
            .unwrap()
        );
        return Ok(());
    }

    ui::section(&format!(
        "设备桌面列表 ({} / {})",
        slots.len(),
        MAX_DESKTOP_SLOTS
    ));
    if slots.is_empty() {
        println!("  {}", "暂无已安装桌面。".yellow());
        return Ok(());
    }
    println!(
        "  {:<8} {:<20} {:<20} {:<10} {:<10} {}",
        "桌面号".bold(),
        "名称".bold(),
        "插件 ID".bold(),
        "版本".bold(),
        "大小".bold(),
        "CRC32".bold()
    );
    println!("  {}", "─".repeat(86).dimmed());
    for s in &slots {
        println!(
            "  桌面 {:<3} {:<20} {:<20} v{:<9} {:<10} 0x{:08X}",
            s.slot,
            s.name,
            s.id,
            s.version,
            ui::format_bytes(s.package_size as u64),
            s.crc32
        );
    }
    println!(
        "\n  {}",
        format!(
            "提示: 当前可替换桌面 1..={}，或顺序导入到桌面 {}（禁止跳号）。",
            slots.len(),
            (slots.len() + 1).min(MAX_DESKTOP_SLOTS)
        )
        .dimmed()
    );
    Ok(())
}

/// Core desktop import logic separated for clean end-to-end testing with `MockTransport`.
pub async fn run_import_with_transport(
    transport: &dyn DeviceTransport,
    path: &Path,
    requested_slot: Option<usize>,
    dry_run: bool,
    json_output: bool,
) -> Result<()> {
    // 1. Local pre-flight validation of `.n4p` binary (magic, API version, CRC32, JSON, assets).
    let pkg = load_package_from_path(path)?;

    // 2. Query current device desktop slots & strictly validate the NO-SKIP rule!
    let existing = transport.list_desktops().await?;
    let existing_count = existing.len();
    let plan = plan_desktop_import(existing_count, requested_slot)?;

    let action_label = match plan {
        DesktopImportPlan::Replace { slot } => {
            let old_name = existing
                .iter()
                .find(|s| s.slot == slot)
                .map(|s| s.name.as_str())
                .unwrap_or("未知桌面");
            format!("替换已有桌面 #{slot} (原: {old_name})")
        }
        DesktopImportPlan::Append { slot } => format!("顺序新增桌面 #{slot}"),
    };

    if dry_run {
        if json_output {
            println!(
                "{}",
                serde_json::to_string_pretty(&json!({
                    "dry_run": true,
                    "existing_count": existing_count,
                    "target_slot": plan.slot_1based(),
                    "mode": if plan.is_replace() { "replace" } else { "append" },
                    "package": pkg,
                }))
                .unwrap()
            );
        } else {
            println!("{} 预检通过（dry-run，未写入设备）", "✓".green().bold());
            ui::kv("目标操作", &action_label);
            ui::kv("插件名称", format!("{} ({})", pkg.name, pkg.plugin_id));
            ui::kv("CRC32", format!("0x{:08X}", pkg.payload_crc32));
        }
        return Ok(());
    }

    if !json_output {
        println!(
            "{} 正在通过 {} {} ({}, {})...",
            "●".cyan(),
            transport.endpoint_label(),
            action_label.bold(),
            pkg.name,
            ui::format_bytes(pkg.package_size as u64)
        );
    }

    let pb = if json_output {
        None
    } else {
        let bar = ProgressBar::new(pkg.package_size as u64);
        bar.set_style(
            ProgressStyle::with_template(
                "  [{bar:30.green/blue}] {bytes}/{total_bytes} ({percent}%)",
            )
            .unwrap()
            .progress_chars("█▓░"),
        );
        Some(bar)
    };

    let cb: Option<ProgressCallback> = pb.clone().map(|bar| {
        Arc::new(move |done: u64, total: Option<u64>| {
            if let Some(t) = total {
                bar.set_length(t);
            }
            bar.set_position(done);
        }) as ProgressCallback
    });

    let res: DesktopImportResult = transport.upload_desktop(plan, &pkg.raw_bytes, cb).await?;
    if let Some(bar) = pb {
        bar.finish_and_clear();
    }

    if json_output {
        println!("{}", serde_json::to_string_pretty(&res).unwrap());
        return Ok(());
    }

    println!(
        "{} 桌面 #{} {}成功！（固件已完成沙盒预演与事务落盘）",
        "✓".green().bold(),
        res.slot,
        if res.replaced { "替换" } else { "导入" }
    );
    ui::kv("桌面名称", &res.name);
    ui::kv("插件 ID", &res.id);
    ui::kv("版本", &res.version);
    ui::kv("CRC32", format!("0x{:08X}", res.crc32));
    Ok(())
}

pub async fn run_remove_with_transport(
    transport: &dyn DeviceTransport,
    slot: usize,
    json_output: bool,
) -> Result<()> {
    if slot == 0 {
        return Err(CliError::InvalidSlotZero);
    }
    let existing = transport.list_desktops().await?;
    if existing.len() <= 1 {
        return Err(CliError::Device {
            code: "LAST_DESKTOP".into(),
            message: "禁止删除最后一个桌面，设备至少需要保留 1 个有效桌面".into(),
        });
    }
    if slot > existing.len() {
        return Err(CliError::Device {
            code: "SLOT_OUT_OF_RANGE".into(),
            message: format!("桌面 #{slot} 不存在（当前已安装桌面 1..={}）", existing.len()),
        });
    }

    transport.remove_desktop(slot).await?;

    if json_output {
        println!(
            "{}",
            serde_json::to_string_pretty(&json!({ "removed_slot": slot, "ok": true })).unwrap()
        );
    } else {
        println!(
            "{} 已删除桌面 #{}，后续桌面槽位已自动前移对齐。",
            "✓".green().bold(),
            slot
        );
    }
    Ok(())
}
