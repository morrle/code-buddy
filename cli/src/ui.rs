use std::sync::OnceLock;

use colored::*;
use regex::Regex;

/// Strip ANSI escape sequences from text (for clean e-paper rendering & log parsing).
pub fn strip_ansi(input: &str) -> String {
    static ANSI_RE: OnceLock<Regex> = OnceLock::new();
    let re = ANSI_RE.get_or_init(|| {
        Regex::new(r"\x1b\[[0-9;?]*[ -/]*[@-~]").expect("valid ANSI regex")
    });
    re.replace_all(input, "").into_owned()
}

/// Render a crisp Unicode resource bar `[████████░░░░] 64%`.
pub fn progress_bar(percent: u8, width: usize) -> String {
    let clamped = percent.min(100) as usize;
    let filled = (clamped * width + 50) / 100;
    let empty = width.saturating_sub(filled);
    let bar = format!("{}{}", "█".repeat(filled), "░".repeat(empty));
    let colored_bar = if clamped >= 85 {
        bar.red().to_string()
    } else if clamped >= 65 {
        bar.yellow().to_string()
    } else {
        bar.green().to_string()
    };
    format!("[{colored_bar}] {:>3}%", clamped)
}

/// Render a battery bar (green when high, yellow when medium, red when low).
pub fn battery_bar(percent: u8, width: usize) -> String {
    let clamped = percent.min(100) as usize;
    let filled = (clamped * width + 50) / 100;
    let empty = width.saturating_sub(filled);
    let bar = format!("{}{}", "█".repeat(filled), "░".repeat(empty));
    let colored_bar = if clamped <= 15 {
        bar.red().to_string()
    } else if clamped <= 35 {
        bar.yellow().to_string()
    } else {
        bar.green().to_string()
    };
    format!("[{colored_bar}] {:>3}%", clamped)
}

/// Format bytes into human-readable units (B / KB / MB).
pub fn format_bytes(bytes: u64) -> String {
    if bytes >= 1024 * 1024 {
        format!("{:.2} MB", bytes as f64 / (1024.0 * 1024.0))
    } else if bytes >= 1024 {
        format!("{:.1} KB", bytes as f64 / 1024.0)
    } else {
        format!("{bytes} B")
    }
}

/// Format seconds into `Xd Xh Xm Xs`.
pub fn format_uptime(secs: u64) -> String {
    let days = secs / 86_400;
    let hours = (secs % 86_400) / 3_600;
    let mins = (secs % 3_600) / 60;
    let rem = secs % 60;
    if days > 0 {
        format!("{days}d {hours}h {mins}m {rem}s")
    } else if hours > 0 {
        format!("{hours}h {mins}m {rem}s")
    } else if mins > 0 {
        format!("{mins}m {rem}s")
    } else {
        format!("{rem}s")
    }
}

/// Print a clean section header.
pub fn section(title: &str) {
    println!("\n{}", format!("▸ {title}").bold().cyan());
}

fn display_width(s: &str) -> usize {
    s.chars()
        .map(|c| {
            let cp = c as u32;
            if (0x1100..=0x115F).contains(&cp)
                || (0x2E80..=0xA4CF).contains(&cp)
                || (0xAC00..=0xD7A3).contains(&cp)
                || (0xF900..=0xFAFF).contains(&cp)
                || (0xFE10..=0xFE6F).contains(&cp)
                || (0xFF00..=0xFF60).contains(&cp)
                || (0x20000..=0x2FFFD).contains(&cp)
            {
                2
            } else {
                1
            }
        })
        .sum()
}

/// Print a formatted key-value row with CJK-aware column alignment.
pub fn kv(key: &str, value: impl std::fmt::Display) {
    let w = display_width(key);
    let pad = 18usize.saturating_sub(w);
    println!("  {}{}{}", key.dimmed(), " ".repeat(pad), value);
}

pub fn success(msg: &str) {
    println!("{} {msg}", "✓".green().bold());
}

pub fn info(msg: &str) {
    println!("{} {msg}", "·".cyan().bold());
}

pub fn warn(msg: &str) {
    println!("{} {msg}", "!".yellow().bold());
}
