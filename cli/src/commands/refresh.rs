use colored::*;

use crate::cli::{GlobalArgs, RefreshArgs};
use crate::commands::connect_active_transport_min_timeout;
use crate::error::Result;
use crate::protocol::RefreshTarget;
use crate::transport::DeviceTransport;
use crate::ui;

pub async fn run_refresh(args: RefreshArgs, global: &GlobalArgs) -> Result<()> {
    let (_profile, transport) = connect_active_transport_min_timeout(global, 45).await?;
    run_refresh_with_transport(
        transport.as_ref(),
        args.target,
        !args.no_render,
        global.json,
    )
    .await
}

pub async fn run_refresh_with_transport(
    transport: &dyn DeviceTransport,
    target: RefreshTarget,
    render_screen: bool,
    json_output: bool,
) -> Result<()> {
    if !json_output {
        println!(
            "{} 正在通过 [{}] 触发设备立即联网刷新 (范围: {})...",
            "●".cyan(),
            transport.endpoint_label(),
            target.as_str()
        );
    }

    let report = transport.refresh_network(target, render_screen).await?;

    if json_output {
        println!("{}", serde_json::to_string_pretty(&report).unwrap());
        return Ok(());
    }

    let (icon, status_text) = match report.status.as_str() {
        "ok" => ("✓".green().bold(), "同步成功".green().bold()),
        "disconnected" => ("!".yellow().bold(), "Wi-Fi 未连接或已断开".yellow().bold()),
        "network_error" => ("✗".red().bold(), "网络同步异常".red().bold()),
        "unconfigured" => ("!".yellow().bold(), "尚未配置 Wi-Fi".yellow().bold()),
        "offline_mode" => ("!".yellow().bold(), "设备处于离线模式".yellow().bold()),
        other => ("●".cyan().bold(), other.normal()),
    };

    println!("{icon} 网络刷新完成: {status_text}");
    ui::kv("刷新范围", &report.target);
    ui::kv("耗时", format!("{} ms", report.duration_ms));
    ui::kv(
        "时间同步",
        if report.time_synced {
            format!(
                "已校时{}",
                report
                    .local_time
                    .as_deref()
                    .map(|t| format!(" ({t})"))
                    .unwrap_or_default()
            )
            .green()
            .to_string()
        } else {
            "未更新".dimmed().to_string()
        },
    );
    if !report.synced_providers.is_empty() {
        ui::kv("已同步数据源", report.synced_providers.join(", "));
    }
    if let Some(weather) = &report.weather_summary {
        ui::kv("天气摘要", weather);
    }
    ui::kv(
        "屏幕刷新",
        if report.screen_refreshed {
            "已触发全刷更新"
        } else {
            "未刷新屏幕"
        },
    );
    if let Some(msg) = &report.message {
        ui::kv("详细信息", msg);
    }
    Ok(())
}
