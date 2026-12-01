use std::time::Duration;

use chrono::Local;
use colored::*;
use regex::Regex;
use tokio::sync::mpsc;
use tokio_util::sync::CancellationToken;

use crate::cli::{GlobalArgs, LogsArgs};
use crate::commands::connect_active_transport;
use crate::error::{CliError, Result};
use crate::protocol::LogLine;

fn level_rank(level: char) -> u8 {
    match level.to_ascii_uppercase() {
        'E' => 1,
        'W' => 2,
        'I' => 3,
        'D' => 4,
        'V' => 5,
        _ => 3,
    }
}

pub async fn run_logs(args: LogsArgs, global: &GlobalArgs) -> Result<()> {
    let (_profile, transport) = connect_active_transport(global).await?;
    let follow = args.follow && !args.no_follow;

    let min_rank = args.level.map(level_rank);
    let grep_re = match &args.grep {
        Some(pat) => Some(
            Regex::new(pat)
                .map_err(|e| CliError::Config(format!("无效的 --grep 正则表达式: {e}")))?,
        ),
        None => None,
    };

    if !global.json && !args.raw {
        eprintln!(
            "{} 正在监听固件日志 [{}] ({}，按 Ctrl+C 退出)...",
            "●".cyan(),
            transport.endpoint_label(),
            if follow { "tail -f 模式" } else { "单次拉取" }
        );
    }

    let (tx, mut rx) = mpsc::channel::<LogLine>(512);
    let cancel = CancellationToken::new();
    let cancel_sig = cancel.clone();

    tokio::spawn(async move {
        let _ = tokio::signal::ctrl_c().await;
        cancel_sig.cancel();
    });

    let stream_cancel = cancel.clone();
    let tail_lines = args.lines;
    let stream_fut = transport.stream_logs(tail_lines, tx, stream_cancel);
    tokio::pin!(stream_fut);

    let mut received = 0usize;
    let mut stream_done = false;

    loop {
        if !follow && received >= args.lines && args.lines > 0 {
            cancel.cancel();
            break;
        }

        let idle_timeout = if follow {
            Duration::from_secs(3600)
        } else {
            Duration::from_millis(1200)
        };

        tokio::select! {
            res = &mut stream_fut, if !stream_done => {
                stream_done = true;
                if let Err(e) = res {
                    return Err(e);
                }
                if rx.is_empty() {
                    break;
                }
            }
            maybe_line = tokio::time::timeout(idle_timeout, rx.recv()) => {
                match maybe_line {
                    Ok(Some(line)) => {
                        if !matches_filter(&line, min_rank, args.tag.as_deref(), grep_re.as_ref()) {
                            continue;
                        }
                        print_log_line(&line, &args, global.json);
                        received += 1;
                    }
                    Ok(None) => break,
                    Err(_) => {
                        if !follow {
                            cancel.cancel();
                            break;
                        }
                    }
                }
            }
            _ = cancel.cancelled() => break,
        }
    }

    Ok(())
}

fn matches_filter(
    line: &LogLine,
    min_rank: Option<u8>,
    tag_filter: Option<&str>,
    grep_re: Option<&Regex>,
) -> bool {
    if let Some(max_allowed_rank) = min_rank {
        if let Some(lvl) = line.level {
            if level_rank(lvl) > max_allowed_rank {
                return false;
            }
        }
    }
    if let Some(tag_want) = tag_filter {
        match &line.tag {
            Some(t) if t.eq_ignore_ascii_case(tag_want) || t.contains(tag_want) => {}
            _ => return false,
        }
    }
    if let Some(re) = grep_re {
        if !re.is_match(&line.raw) {
            return false;
        }
    }
    true
}

fn print_log_line(line: &LogLine, args: &LogsArgs, json_output: bool) {
    if json_output {
        println!("{}", serde_json::to_string(line).unwrap());
        return;
    }

    let prefix = if args.timestamps {
        format!("{} ", Local::now().format("%H:%M:%S%.3f").to_string().dimmed())
    } else {
        String::new()
    };

    if args.raw {
        println!("{prefix}{}", line.raw);
        return;
    }

    if let (Some(lvl), Some(tag)) = (line.level, &line.tag) {
        let ts = line
            .timestamp_ms
            .map(|t| format!("({t})"))
            .unwrap_or_default();
        let (badge, msg_colored) = match lvl {
            'E' => ("E".red().bold(), line.message.red().to_string()),
            'W' => ("W".yellow().bold(), line.message.yellow().to_string()),
            'I' => ("I".green().bold(), line.message.normal().to_string()),
            'D' => ("D".cyan().bold(), line.message.dimmed().to_string()),
            'V' => ("V".dimmed(), line.message.dimmed().to_string()),
            _ => (lvl.to_string().normal(), line.message.clone()),
        };
        println!(
            "{prefix}{} {} {}: {}",
            badge,
            ts.dimmed(),
            tag.cyan(),
            msg_colored
        );
    } else {
        println!("{prefix}{}", line.raw);
    }
}
