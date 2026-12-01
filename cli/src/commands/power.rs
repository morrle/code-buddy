use std::io::{self, Write};

use colored::*;
use serde_json::json;

use crate::cli::{GlobalArgs, RebootArgs, ShutdownArgs};
use crate::commands::connect_active_transport;
use crate::error::Result;
use crate::protocol::PowerAction;
use crate::transport::DeviceTransport;
use crate::ui;

pub async fn run_reboot(args: RebootArgs, global: &GlobalArgs) -> Result<()> {
    let (_profile, transport) = connect_active_transport(global).await?;
    run_power_with_transport(
        transport.as_ref(),
        PowerAction::Reboot,
        args.delay_ms,
        global.json,
    )
    .await
}

pub async fn run_shutdown(args: ShutdownArgs, global: &GlobalArgs) -> Result<()> {
    if !args.yes && !global.json {
        print!(
            "{} 关机将清空墨水屏并切断电池自锁供电（需长按设备电源键重新开机），确认关机？[y/N]: ",
            "!".yellow().bold()
        );
        io::stdout().flush()?;
        let mut answer = String::new();
        io::stdin().read_line(&mut answer)?;
        let ans = answer.trim().to_ascii_lowercase();
        if ans != "y" && ans != "yes" {
            println!("{}", "已取消关机操作。".dimmed());
            return Ok(());
        }
    }

    let (_profile, transport) = connect_active_transport(global).await?;
    run_power_with_transport(
        transport.as_ref(),
        PowerAction::Shutdown,
        args.delay_ms,
        global.json,
    )
    .await
}

pub async fn run_power_with_transport(
    transport: &dyn DeviceTransport,
    action: PowerAction,
    delay_ms: u32,
    json_output: bool,
) -> Result<()> {
    let ack = transport.power_control(action, delay_ms).await?;

    if json_output {
        println!("{}", serde_json::to_string_pretty(&ack).unwrap());
        return Ok(());
    }

    let label = match action {
        PowerAction::Reboot => "重启",
        PowerAction::Shutdown => "关机",
    };

    if ack.accepted {
        println!(
            "{} 已向 [{}] 发送{}指令，设备将在 {} ms 后执行。",
            "✓".green().bold(),
            transport.endpoint_label(),
            label,
            ack.delay_ms
        );
        if action == PowerAction::Shutdown {
            ui::kv("唤醒提示", "重新开机请长按设备实体电源键 (DOWN)");
        }
    } else {
        println!(
            "{} 设备未接受{}指令: {}",
            "!".yellow().bold(),
            label,
            json!(ack)
        );
    }
    Ok(())
}
