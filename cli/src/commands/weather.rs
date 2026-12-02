use std::fs;
use std::path::Path;

use base64::Engine;
use colored::*;

use crate::cli::{GlobalArgs, WeatherAction, WeatherArgs};
use crate::commands::{connect_active_transport, connect_active_transport_min_timeout};
use crate::error::{CliError, Result};
use crate::protocol::{WeatherConfigRequest, WeatherConfigStatus};
use crate::ui;

/// Parse an Ed25519 PKCS#8 PEM file/string (or 64-char hex seed) and return
/// the 32-byte raw private seed as a 64-char lowercase hex string.
pub fn parse_ed25519_private_seed_hex(input: &str) -> Result<String> {
    let trimmed = input.trim();
    if trimmed.is_empty() {
        return Err(CliError::Config("Ed25519 私钥不能为空".into()));
    }

    // Load from file if input looks like a path that exists on disk.
    let content = if !trimmed.contains("-----BEGIN") && Path::new(trimmed).is_file() {
        fs::read_to_string(trimmed).map_err(|e| {
            CliError::Config(format!("无法读取私钥文件 `{trimmed}`: {e}"))
        })?
    } else {
        trimmed.to_string()
    };
    let text = content.trim();

    if text.contains("BEGIN PUBLIC KEY") {
        return Err(CliError::Config(
            "检测到你传入的是公钥文件 (BEGIN PUBLIC KEY)：公钥应上传到和风天气控制台，设备端需要传入私钥文件 (ed25519-private.pem)".into(),
        ));
    }

    // 1. Direct 64-char hex seed
    if text.len() == 64 && text.chars().all(|c| c.is_ascii_hexdigit()) {
        return Ok(text.to_ascii_lowercase());
    }

    // 2. PKCS#8 PEM (`-----BEGIN PRIVATE KEY-----`)
    if !text.contains("BEGIN PRIVATE KEY") {
        return Err(CliError::Config(format!(
            "无法识别私钥格式：请传入 OpenSSL 生成的 PKCS#8 Ed25519 私钥文件路径（如 ./ed25519-private.pem），或直接传入 64 位十六进制种子（当前路径不存在或格式无效: `{trimmed}`）"
        )));
    }

    let b64: String = text
        .lines()
        .map(str::trim)
        .filter(|l| !l.is_empty() && !l.starts_with("-----"))
        .collect();

    let der = base64::engine::general_purpose::STANDARD
        .decode(&b64)
        .map_err(|e| CliError::Config(format!("私钥 PEM Base64 解码失败: {e}")))?;

    // Standard RFC 8410 Ed25519 PKCS#8 DER contains OID 1.3.101.112 (06 03 2b 65 70)
    // followed by OCTET STRING wrapping OCTET STRING of 32 bytes: 04 22 04 20 <32 bytes>.
    const ED25519_PKCS8_MARKER: &[u8] = &[0x06, 0x03, 0x2b, 0x65, 0x70, 0x04, 0x22, 0x04, 0x20];
    let pos = der
        .windows(ED25519_PKCS8_MARKER.len())
        .position(|w| w == ED25519_PKCS8_MARKER)
        .ok_or_else(|| {
            CliError::Config(
                "PEM 不是有效的 PKCS#8 Ed25519 私钥（未找到 Ed25519 OID 1.3.101.112）。请使用 `openssl genpkey -algorithm ED25519 -out ed25519-private.pem` 生成。".into(),
            )
        })?;

    let seed_start = pos + ED25519_PKCS8_MARKER.len();
    if der.len() < seed_start + 32 {
        return Err(CliError::Config(
            "Ed25519 私钥 DER 数据不完整（不足 32 字节种子）".into(),
        ));
    }

    let seed = &der[seed_start..seed_start + 32];
    let mut hex = String::with_capacity(64);
    for b in seed {
        use std::fmt::Write;
        let _ = write!(&mut hex, "{b:02x}");
    }
    Ok(hex)
}

fn normalize_host(raw: &str) -> String {
    raw.trim()
        .trim_start_matches("https://")
        .trim_start_matches("http://")
        .trim_end_matches('/')
        .to_string()
}

fn print_weather_status(st: &WeatherConfigStatus) {
    ui::kv("天气服务商", "和风天气 (QWeather · JWT EdDSA)");
    ui::kv(
        "激活状态",
        if st.activated {
            "已激活".green().bold().to_string()
        } else {
            "未激活（需配置 API Host / 开发者 ID / 项目 ID / 凭据 ID / Ed25519 私钥）"
                .yellow()
                .to_string()
        },
    );
    if let Some(host) = &st.api_host {
        ui::kv("API Host", host);
    }
    if let Some(iss) = &st.developer_id {
        ui::kv("开发者 ID (iss)", iss);
    }
    if let Some(sub) = &st.project_id {
        ui::kv("项目 ID (sub)", sub);
    }
    if let Some(kid) = &st.key_id {
        ui::kv("凭据 ID (kid)", kid);
    }
    ui::kv(
        "Ed25519 私钥",
        if st.has_private_key {
            match &st.public_key_fingerprint {
                Some(fp) => format!("已写入 NVS（派生公钥指纹 {fp}）").green().to_string(),
                None => "已写入 NVS".green().to_string(),
            }
        } else {
            "未配置".dimmed().to_string()
        },
    );
    if let Some(msg) = &st.message {
        ui::kv("设备说明", msg);
    }
}

pub async fn run_weather(args: WeatherArgs, global: &GlobalArgs) -> Result<()> {
    match args.action {
        WeatherAction::Set {
            api_host,
            developer_id,
            project_id,
            key_id,
            private_key,
            no_sync,
        } => {
            let api_host = normalize_host(&api_host);
            let iss = developer_id.trim().to_string();
            let sub = project_id.trim().to_string();
            let kid = key_id.trim().to_string();
            if api_host.is_empty() {
                return Err(CliError::Config("`--api-host` (和风专属 API Host) 不能为空".into()));
            }
            if iss.is_empty() {
                return Err(CliError::Config("`--developer-id` (开发者 ID / iss) 不能为空".into()));
            }
            if sub.is_empty() {
                return Err(CliError::Config("`--project-id` (项目 ID / sub) 不能为空".into()));
            }
            if kid.is_empty() {
                return Err(CliError::Config("`--key-id` (凭据 ID / kid) 不能为空".into()));
            }
            let private_key_hex = parse_ed25519_private_seed_hex(&private_key)?;

            let req = WeatherConfigRequest {
                api_host: api_host.clone(),
                developer_id: iss,
                project_id: sub,
                key_id: kid,
                private_key_hex,
                sync_now: !no_sync,
            };

            let (_profile, transport) =
                connect_active_transport_min_timeout(global, if req.sync_now { 45 } else { 10 })
                    .await?;

            if !global.json {
                println!(
                    "{} 正在通过 [{}] 配置和风天气 JWT 凭据 ({}) ...",
                    "●".cyan(),
                    transport.endpoint_label(),
                    api_host.bold()
                );
            }

            let st = transport.set_weather_config(&req).await?;
            if global.json {
                println!("{}", serde_json::to_string_pretty(&st).unwrap());
                return Ok(());
            }

            println!("{} 和风天气 JWT 凭据已写入设备 NVS！", "✓".green().bold());
            print_weather_status(&st);
            Ok(())
        }
        WeatherAction::Status => {
            let (_profile, transport) = connect_active_transport(global).await?;
            let st = transport.get_weather_config().await?;
            if global.json {
                println!("{}", serde_json::to_string_pretty(&st).unwrap());
                return Ok(());
            }
            ui::section("和风天气 (QWeather JWT) 状态");
            print_weather_status(&st);
            if !st.activated {
                println!();
                println!("  激活步骤:");
                println!("    1. 将公钥 ed25519-public.pem 上传到和风天气控制台并获取「开发者 ID (iss)」、「项目 ID (sub)」与「凭据 ID (kid)」");
                println!("    2. 执行以下命令将私钥与配置写入设备:");
                println!("       code-buddy weather set --api-host <专属API_Host> --developer-id <开发者ID> --project-id <项目ID> --key-id <凭据ID> --private-key ./ed25519-private.pem");
            }
            Ok(())
        }
        WeatherAction::Clear => {
            let (_profile, transport) = connect_active_transport(global).await?;
            let st = transport.clear_weather_config().await?;
            if global.json {
                println!("{}", serde_json::to_string_pretty(&st).unwrap());
                return Ok(());
            }
            println!("{} 已清除和风天气 JWT 凭据并停用天气联网同步。", "✓".green().bold());
            print_weather_status(&st);
            Ok(())
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_rfc8410_ed25519_pkcs8_pem() {
        // RFC 8410 Section 10.3 example Ed25519 private key PEM
        let pem = "\
-----BEGIN PRIVATE KEY-----
MC4CAQAwBQYDK2VwBCIEINTuctv5E1hK1bbY8fdp+K06/nwoy/HU++CXqI9EdVhC
-----END PRIVATE KEY-----";
        let seed_hex = parse_ed25519_private_seed_hex(pem).unwrap();
        assert_eq!(
            seed_hex,
            "d4ee72dbf913584ad5b6d8f1f769f8ad3afe7c28cbf1d4fbe097a88f44755842"
        );
    }

    #[test]
    fn rejects_public_key_pem_with_clear_hint() {
        let pub_pem = "\
-----BEGIN PUBLIC KEY-----
MCowBQYDK2VwAyEAGb9ECWmEzf6FQbrBZ9w7lshQhqowtrbLDFw4rXAxZuE=
-----END PUBLIC KEY-----";
        let err = parse_ed25519_private_seed_hex(pub_pem).unwrap_err();
        assert!(err.to_string().contains("公钥"));
    }
}
