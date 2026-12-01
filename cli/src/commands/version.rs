use colored::*;
use serde_json::json;

use crate::cli::GlobalArgs;
use crate::protocol::PROTOCOL_VERSION;
use crate::ui;

pub fn run_version(global: &GlobalArgs) {
    let version = env!("CARGO_PKG_VERSION");
    let git_hash = env!("CB_GIT_HASH");
    let target = env!("CB_BUILD_TARGET");

    if global.json {
        println!(
            "{}",
            serde_json::to_string_pretty(&json!({
                "name": env!("CARGO_PKG_NAME"),
                "version": version,
                "git_commit": git_hash,
                "target": target,
                "protocol_version": PROTOCOL_VERSION,
                "transports": ["usb", "wifi", "ble"],
            }))
            .unwrap()
        );
        return;
    }

    println!(
        "{} {}",
        "code-buddy".bold().cyan(),
        format!("v{version}").bold()
    );
    ui::kv("Git Commit", git_hash);
    ui::kv("构建目标", target);
    ui::kv("设备协议版本", format!("v{PROTOCOL_VERSION}"));
    ui::kv("支持连接方式", "Bluetooth BLE / Wi-Fi (HTTP+WS) / USB-Serial");
}
