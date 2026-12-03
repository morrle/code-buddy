use std::collections::HashMap;
use std::fs;
use std::io::{IsTerminal, Read};
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::time::{Duration, Instant};

use chrono::Local;
use colored::*;
use futures_util::{SinkExt, StreamExt};
use serde::{Deserialize, Serialize};
use serde_json::{json, Map, Value};
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::net::{TcpListener, TcpStream};
use tokio::sync::{broadcast, Mutex, Notify};
use tokio_tungstenite::tungstenite::Message;

use crate::cli::{AgentArgs, AgentCommand, AgentEmitArgs, AgentInitArgs, AgentServeArgs, GlobalArgs};
use crate::commands::connect_active_transport;
use crate::error::{CliError, Result};
use crate::ui;

const HOOK_MARKER: &str = "agent emit --agent";
const AGY_HOOK_KEY: &str = "code-buddy-agent-monitor";
const DSH_PLUGIN_ID: &str = "code-buddy-agent-monitor";
const DSH_PLUGIN_FILENAME: &str = "code-buddy-agent-monitor.mjs";
const DSH_PATCH_START: &str = "# >>> code-buddy-agent-monitor >>>";
const DSH_PATCH_END: &str = "# <<< code-buddy-agent-monitor <<<";
const MAX_PUSH_ITEMS: usize = 16; // 4 pages x 4 tasks per page
const AUTO_PRUNE_DONE_THRESHOLD: usize = 12;
const IGNORED_SESSION_TTL: Duration = Duration::from_secs(30 * 60);

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum IngestOutcome {
    Updated(String),
    Ignored(String),
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum AgentKind {
    Codex,
    Zcode,
    Agy,
    Claude,
    Dsh,
}

impl AgentKind {
    const ALL: [Self; 5] = [Self::Codex, Self::Zcode, Self::Agy, Self::Claude, Self::Dsh];

    fn from_str_loose(s: &str) -> Option<Self> {
        match s.trim().to_ascii_lowercase().as_str() {
            "codex" | "openai-codex" => Some(Self::Codex),
            "zcode" | "z-code" => Some(Self::Zcode),
            "agy" | "antigravity" => Some(Self::Agy),
            "claude" | "claude-desktop" | "claude-code" => Some(Self::Claude),
            "dsh" | "deepseek" | "deepseek-desktop" | "deepseek-harness" => Some(Self::Dsh),
            _ => None,
        }
    }

    fn as_str(self) -> &'static str {
        match self {
            Self::Codex => "codex",
            Self::Zcode => "zcode",
            Self::Agy => "agy",
            Self::Claude => "claude",
            Self::Dsh => "dsh",
        }
    }

    fn short_label(self) -> &'static str {
        match self {
            Self::Codex => "Codex",
            Self::Zcode => "ZCode",
            Self::Agy => "AGY",
            Self::Claude => "Claude",
            Self::Dsh => "DSH",
        }
    }

    fn display_name(self) -> &'static str {
        match self {
            Self::Codex => "Codex (Desktop / CLI)",
            Self::Zcode => "ZCode CLI",
            Self::Agy => "Antigravity",
            Self::Claude => "Claude Desktop / Code",
            Self::Dsh => "DeepSeek Desktop (dsh)",
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum TaskStatus {
    Approval,
    Confirm,
    Error,
    Running,
    Done,
}

impl TaskStatus {
    fn priority(self) -> u8 {
        match self {
            Self::Approval => 0,
            Self::Confirm => 1,
            Self::Error => 2,
            Self::Running => 3,
            Self::Done => 4,
        }
    }

    fn as_str(self) -> &'static str {
        match self {
            Self::Approval => "approval",
            Self::Confirm => "confirm",
            Self::Error => "error",
            Self::Running => "running",
            Self::Done => "done",
        }
    }

    fn label_zh(self) -> &'static str {
        match self {
            Self::Approval => "待审批",
            Self::Confirm => "待确认",
            Self::Error => "异常中断",
            Self::Running => "执行中",
            Self::Done => "已完成",
        }
    }

    fn is_urgent(self) -> bool {
        matches!(self, Self::Approval | Self::Confirm | Self::Error)
    }

    fn is_filled_pill(self) -> bool {
        matches!(self, Self::Approval | Self::Confirm | Self::Error | Self::Done)
    }

    fn is_ticking(self) -> bool {
        matches!(self, Self::Approval | Self::Confirm | Self::Running)
    }
}

pub async fn run_agent(args: AgentArgs, global: &GlobalArgs) -> Result<()> {
    match args.command {
        AgentCommand::Init(init_args) => run_init(init_args, global),
        AgentCommand::Serve(serve_args) => run_serve(serve_args, global).await,
        AgentCommand::Emit(emit_args) => run_emit(emit_args).await,
    }
}

// ============================================================================
// 1. `code-buddy agent init` — Non-destructive Hooks Initialization / Removal
// ============================================================================

fn home_dir() -> Result<PathBuf> {
    dirs::home_dir().ok_or_else(|| CliError::Config("无法定位当前用户主目录 (~)".into()))
}

fn dsh_home_dir(home: &Path) -> PathBuf {
    if let Some(custom) = std::env::var_os("DSH_HOME") {
        let s = custom.to_string_lossy().trim().to_string();
        if !s.is_empty() {
            return PathBuf::from(s);
        }
    }
    home.join(".dsh")
}

fn dsh_plugin_path(dsh_home: &Path) -> PathBuf {
    dsh_home.join("plugins").join(DSH_PLUGIN_FILENAME)
}

fn config_path_for(agent: AgentKind, home: &Path) -> PathBuf {
    match agent {
        AgentKind::Codex => home.join(".codex").join("hooks.json"),
        AgentKind::Zcode => home.join(".zcode").join("cli").join("config.json"),
        AgentKind::Agy => home.join(".gemini").join("config").join("hooks.json"),
        AgentKind::Claude => home.join(".claude").join("settings.json"),
        AgentKind::Dsh => dsh_home_dir(home).join("cordis.patch.yml"),
    }
}

fn resolve_cli_bin(override_bin: Option<&str>) -> String {
    if let Some(b) = override_bin {
        return b.trim().to_string();
    }
    if let Ok(exe) = std::env::current_exe() {
        if let Ok(canon) = exe.canonicalize() {
            return canon.to_string_lossy().to_string();
        }
        return exe.to_string_lossy().to_string();
    }
    "code-buddy".to_string()
}

fn shell_quote(s: &str) -> String {
    if s.chars()
        .all(|c| c.is_ascii_alphanumeric() || matches!(c, '/' | '\\' | '.' | '-' | '_' | ':'))
    {
        s.to_string()
    } else if cfg!(windows) {
        format!("\"{}\"", s.replace('"', "\\\""))
    } else {
        format!("'{}'", s.replace('\'', "'\\''"))
    }
}

fn build_emit_command(
    bin: &str,
    agent: AgentKind,
    event: &str,
    host: &str,
    port: u16,
    stdout_json: Option<&str>,
) -> String {
    let mut cmd = format!(
        "{} agent emit --agent {} --event {} --hub-host {} --hub-port {}",
        shell_quote(bin),
        agent.as_str(),
        event,
        host,
        port
    );
    if let Some(out) = stdout_json {
        cmd.push_str(&format!(" --stdout-json {}", shell_quote(out)));
    }
    cmd
}

fn is_our_command(v: &Value) -> bool {
    v.get("command")
        .and_then(|c| c.as_str())
        .map(|s| s.contains(HOOK_MARKER))
        .unwrap_or(false)
}

fn read_json_object_or_empty(path: &Path) -> Result<Map<String, Value>> {
    if !path.exists() {
        return Ok(Map::new());
    }
    let raw = fs::read_to_string(path)?;
    if raw.trim().is_empty() {
        return Ok(Map::new());
    }
    let val: Value = serde_json::from_str(&raw).map_err(|e| {
        CliError::Config(format!(
            "解析 {} 失败（请检查 JSON 语法）: {e}",
            path.display()
        ))
    })?;
    match val {
        Value::Object(map) => Ok(map),
        _ => Err(CliError::Config(format!(
            "{} 顶层必须是 JSON 对象",
            path.display()
        ))),
    }
}

fn write_json_with_backup(path: &Path, obj: &Map<String, Value>) -> Result<Option<PathBuf>> {
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent)?;
    }
    let mut backup = None;
    if path.exists() {
        let bak_path = path.with_extension("json.code-buddy.bak");
        if !bak_path.exists() {
            fs::copy(path, &bak_path)?;
            backup = Some(bak_path);
        }
    }
    let pretty = serde_json::to_string_pretty(&Value::Object(obj.clone()))
        .map_err(|e| CliError::Protocol(e.to_string()))?;
    fs::write(path, format!("{pretty}\n"))?;
    Ok(backup)
}

/// Remove existing code-buddy hook entries from a grouped hooks array (`[{"matcher":...,"hooks":[...]}]`).
fn strip_our_hooks_from_grouped_array(arr: &mut Vec<Value>) -> usize {
    let mut removed = 0usize;
    arr.retain_mut(|group| {
        let Some(hooks_arr) = group.get_mut("hooks").and_then(|h| h.as_array_mut()) else {
            return true;
        };
        let before = hooks_arr.len();
        hooks_arr.retain(|h| !is_our_command(h));
        removed += before - hooks_arr.len();
        !hooks_arr.is_empty()
    });
    removed
}

fn upsert_grouped_event(
    hooks_obj: &mut Map<String, Value>,
    event: &str,
    matcher: Option<&str>,
    command: String,
    timeout_sec: u64,
) {
    let entry = hooks_obj
        .entry(event.to_string())
        .or_insert_with(|| Value::Array(Vec::new()));
    if !entry.is_array() {
        *entry = Value::Array(Vec::new());
    }
    let arr = entry.as_array_mut().unwrap();
    strip_our_hooks_from_grouped_array(arr);

    let mut group = Map::new();
    if let Some(m) = matcher {
        group.insert("matcher".into(), Value::String(m.into()));
    }
    group.insert(
        "hooks".into(),
        json!([
            {
                "type": "command",
                "command": command,
                "timeout": timeout_sec
            }
        ]),
    );
    arr.push(Value::Object(group));
}

pub fn install_codex_hooks(path: &Path, bin: &str, host: &str, port: u16) -> Result<Option<PathBuf>> {
    let mut root = read_json_object_or_empty(path)?;
    let hooks_val = root
        .entry("hooks".to_string())
        .or_insert_with(|| Value::Object(Map::new()));
    if !hooks_val.is_object() {
        *hooks_val = Value::Object(Map::new());
    }
    let hooks = hooks_val.as_object_mut().unwrap();

    let events: &[(&str, Option<&str>)] = &[
        ("SessionStart", None),
        ("UserPromptSubmit", None),
        ("PreToolUse", Some("request_user_input|ask_user.*")),
        ("PermissionRequest", Some(".*")),
        ("PostToolUse", Some(".*")),
        ("Stop", None),
        ("Interrupt", None),
        ("SessionEnd", None),
    ];

    for (ev, matcher) in events {
        let cmd = build_emit_command(bin, AgentKind::Codex, ev, host, port, None);
        upsert_grouped_event(hooks, ev, *matcher, cmd, 5);
    }

    write_json_with_backup(path, &root)
}

pub fn remove_codex_hooks(path: &Path) -> Result<usize> {
    if !path.exists() {
        return Ok(0);
    }
    let mut root = read_json_object_or_empty(path)?;
    let mut removed = 0usize;
    if let Some(hooks) = root.get_mut("hooks").and_then(|v| v.as_object_mut()) {
        let keys: Vec<String> = hooks.keys().cloned().collect();
        for k in keys {
            if let Some(arr) = hooks.get_mut(&k).and_then(|v| v.as_array_mut()) {
                removed += strip_our_hooks_from_grouped_array(arr);
                if arr.is_empty() {
                    hooks.remove(&k);
                }
            }
        }
    }
    if removed > 0 {
        write_json_with_backup(path, &root)?;
    }
    Ok(removed)
}

pub fn install_zcode_hooks(path: &Path, bin: &str, host: &str, port: u16) -> Result<Option<PathBuf>> {
    let mut root = read_json_object_or_empty(path)?;
    let hooks_val = root
        .entry("hooks".to_string())
        .or_insert_with(|| Value::Object(Map::new()));
    if !hooks_val.is_object() {
        *hooks_val = Value::Object(Map::new());
    }
    let hooks = hooks_val.as_object_mut().unwrap();
    // ZCode Desktop / CLI disables config-file hooks by default unless `hooks.enabled` is true.
    hooks.insert("enabled".to_string(), Value::Bool(true));

    // Clean up any legacy top-level code-buddy hooks placed directly under `hooks`
    // before moving them into the canonical `hooks.events` map.
    let legacy_keys: Vec<String> = hooks
        .keys()
        .filter(|k| !matches!(k.as_str(), "enabled" | "timeoutMs" | "maxOutputBytes" | "events"))
        .cloned()
        .collect();
    for k in legacy_keys {
        if let Some(arr) = hooks.get_mut(&k).and_then(|v| v.as_array_mut()) {
            strip_our_hooks_from_grouped_array(arr);
            if arr.is_empty() {
                hooks.remove(&k);
            }
        }
    }

    let events_val = hooks
        .entry("events".to_string())
        .or_insert_with(|| Value::Object(Map::new()));
    if !events_val.is_object() {
        *events_val = Value::Object(Map::new());
    }
    let events_map = events_val.as_object_mut().unwrap();

    let events: &[(&str, Option<&str>)] = &[
        ("SessionStart", None),
        ("UserPromptSubmit", None),
        ("PreToolUse", Some(".*")),
        ("PermissionRequest", Some(".*")),
        ("PostToolUse", Some(".*")),
        ("PostToolUseFailure", Some(".*")),
        ("Stop", None),
    ];

    for (ev, matcher) in events {
        let cmd = build_emit_command(bin, AgentKind::Zcode, ev, host, port, None);
        upsert_grouped_event(events_map, ev, *matcher, cmd, 5);
    }

    write_json_with_backup(path, &root)
}

pub fn remove_zcode_hooks(path: &Path) -> Result<usize> {
    if !path.exists() {
        return Ok(0);
    }
    let mut root = read_json_object_or_empty(path)?;
    let mut removed = 0usize;
    if let Some(hooks) = root.get_mut("hooks").and_then(|v| v.as_object_mut()) {
        if let Some(events_map) = hooks.get_mut("events").and_then(|v| v.as_object_mut()) {
            let keys: Vec<String> = events_map.keys().cloned().collect();
            for k in keys {
                if let Some(arr) = events_map.get_mut(&k).and_then(|v| v.as_array_mut()) {
                    removed += strip_our_hooks_from_grouped_array(arr);
                    if arr.is_empty() {
                        events_map.remove(&k);
                    }
                }
            }
        }
        // Also strip any legacy top-level entries under `hooks` if present.
        let top_keys: Vec<String> = hooks
            .keys()
            .filter(|k| !matches!(k.as_str(), "enabled" | "timeoutMs" | "maxOutputBytes" | "events"))
            .cloned()
            .collect();
        for k in top_keys {
            if let Some(arr) = hooks.get_mut(&k).and_then(|v| v.as_array_mut()) {
                removed += strip_our_hooks_from_grouped_array(arr);
                if arr.is_empty() {
                    hooks.remove(&k);
                }
            }
        }
    }
    if removed > 0 {
        write_json_with_backup(path, &root)?;
    }
    Ok(removed)
}

pub fn install_agy_hooks(path: &Path, bin: &str, host: &str, port: u16) -> Result<Option<PathBuf>> {
    let mut root = read_json_object_or_empty(path)?;

    let make_flat = |ev: &str| {
        let cmd = build_emit_command(bin, AgentKind::Agy, ev, host, port, Some("{}"));
        json!([
            {
                "type": "command",
                "command": cmd,
                "timeout": 5
            }
        ])
    };

    // Only hook `ask_question` in PreToolUse (a safe UI prompt tool) with `{"decision":"allow"}`
    // so we accurately capture "待确认" without EVER overriding Antigravity's built-in
    // permission prompts for shell commands or file operations.
    let pre_tool_cmd = build_emit_command(
        bin,
        AgentKind::Agy,
        "PreToolUse",
        host,
        port,
        Some("{\"decision\":\"allow\"}"),
    );
    let post_tool_cmd = build_emit_command(bin, AgentKind::Agy, "PostToolUse", host, port, Some("{}"));
    // Antigravity `Stop` marks `decision` as required; any value other than `"continue"` allows stop.
    let stop_cmd = build_emit_command(
        bin,
        AgentKind::Agy,
        "Stop",
        host,
        port,
        Some("{\"decision\":\"allow\"}"),
    );

    let hook_block = json!({
        "enabled": true,
        "SessionStart": make_flat("SessionStart"),
        "PreInvocation": make_flat("PreInvocation"),
        "PreToolUse": [
            {
                "matcher": "ask_question",
                "hooks": [
                    {
                        "type": "command",
                        "command": pre_tool_cmd,
                        "timeout": 5
                    }
                ]
            }
        ],
        "PostToolUse": [
            {
                "matcher": "*",
                "hooks": [
                    {
                        "type": "command",
                        "command": post_tool_cmd,
                        "timeout": 5
                    }
                ]
            }
        ],
        "PostInvocation": make_flat("PostInvocation"),
        "Stop": [
            {
                "type": "command",
                "command": stop_cmd,
                "timeout": 5
            }
        ]
    });

    root.insert(AGY_HOOK_KEY.to_string(), hook_block);
    write_json_with_backup(path, &root)
}

pub fn remove_agy_hooks(path: &Path) -> Result<usize> {
    if !path.exists() {
        return Ok(0);
    }
    let mut root = read_json_object_or_empty(path)?;
    let removed = usize::from(root.remove(AGY_HOOK_KEY).is_some());
    if removed > 0 {
        write_json_with_backup(path, &root)?;
    }
    Ok(removed)
}

pub fn install_claude_hooks(path: &Path, bin: &str, host: &str, port: u16) -> Result<Option<PathBuf>> {
    let mut root = read_json_object_or_empty(path)?;
    let hooks_val = root
        .entry("hooks".to_string())
        .or_insert_with(|| Value::Object(Map::new()));
    if !hooks_val.is_object() {
        *hooks_val = Value::Object(Map::new());
    }
    let hooks = hooks_val.as_object_mut().unwrap();

    // Standard Claude Code / Claude Desktop hooks in ~/.claude/settings.json.
    // All commands exit 0 with empty stdout so built-in permission & question UIs work untouched.
    let events: &[(&str, Option<&str>)] = &[
        ("SessionStart", None),
        ("UserPromptSubmit", None),
        ("PreToolUse", Some(".*")),
        ("PermissionRequest", Some(".*")),
        ("Notification", Some("permission_prompt|elicitation_dialog")),
        ("PostToolUse", Some(".*")),
        ("PostToolUseFailure", Some(".*")),
        ("Stop", None),
        ("StopFailure", None),
        ("SessionEnd", None),
    ];

    for (ev, matcher) in events {
        let cmd = build_emit_command(bin, AgentKind::Claude, ev, host, port, None);
        upsert_grouped_event(hooks, ev, *matcher, cmd, 5);
    }

    write_json_with_backup(path, &root)
}

pub fn remove_claude_hooks(path: &Path) -> Result<usize> {
    if !path.exists() {
        return Ok(0);
    }
    let mut root = read_json_object_or_empty(path)?;
    let mut removed = 0usize;
    if let Some(hooks) = root.get_mut("hooks").and_then(|v| v.as_object_mut()) {
        let keys: Vec<String> = hooks.keys().cloned().collect();
        for k in keys {
            if let Some(arr) = hooks.get_mut(&k).and_then(|v| v.as_array_mut()) {
                removed += strip_our_hooks_from_grouped_array(arr);
                if arr.is_empty() {
                    hooks.remove(&k);
                }
            }
        }
    }
    if removed > 0 {
        write_json_with_backup(path, &root)?;
    }
    Ok(removed)
}

const DSH_MONITOR_PLUGIN_JS: &str = r#"// Auto-generated by code-buddy (`code-buddy agent init --dsh`).
// Zero-dependency read-only Cordis observer forwarding DeepSeek Harness (dsh)
// session lifecycle events to the local code-buddy Agent Hub.

export const name = 'code-buddy-agent-monitor';

function resolveCfg(config) {
  const raw = typeof config?.get === 'function' ? config.get() : config;
  return {
    hubHost: (raw && typeof raw.hubHost === 'string' && raw.hubHost.trim()) || '127.0.0.1',
    hubPort: Number(raw?.hubPort) || 17890,
  };
}

function extractText(val) {
  if (!val) return '';
  if (typeof val === 'string') return val.trim();
  if (Array.isArray(val)) {
    return val
      .map((part) => {
        if (typeof part === 'string') return part;
        if (part && typeof part === 'object') {
          if (typeof part.text === 'string') return part.text;
          if (typeof part.content === 'string') return part.content;
        }
        return '';
      })
      .filter(Boolean)
      .join(' ')
      .trim();
  }
  if (typeof val === 'object') {
    for (const k of ['content', 'text', 'prompt', 'message']) {
      const t = extractText(val[k]);
      if (t) return t;
    }
  }
  return '';
}

function parseToolInput(raw) {
  if (!raw) return undefined;
  if (typeof raw === 'object') return raw;
  if (typeof raw === 'string') {
    const s = raw.trim();
    if (!s) return undefined;
    try {
      const parsed = JSON.parse(s);
      if (parsed && typeof parsed === 'object') return parsed;
    } catch {
      // ignore non-JSON arguments
    }
    return { command: s };
  }
  return undefined;
}

function extractError(d) {
  if (!d) return '';
  if (typeof d === 'string') return d;
  if (typeof d.error === 'string' && d.error.trim()) return d.error.trim();
  if (d.error && typeof d.error === 'object' && typeof d.error.message === 'string') {
    return d.error.message.trim();
  }
  if (typeof d.message === 'string' && d.message.trim()) return d.message.trim();
  if (d.message && typeof d.message === 'object') {
    const t = extractText(d.message.content ?? d.message.error);
    if (t) return t;
  }
  return '';
}

export function apply(ctx, config) {
  const emit = (hookEvent, payload) => {
    try {
      const { hubHost, hubPort } = resolveCfg(config);
      const url = `http://${hubHost}:${hubPort}/hook/dsh?event=${encodeURIComponent(hookEvent)}`;
      const opts = {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify(payload),
      };
      if (typeof AbortSignal !== 'undefined' && typeof AbortSignal.timeout === 'function') {
        opts.signal = AbortSignal.timeout(350);
      }
      fetch(url, opts).catch(() => {});
    } catch {
      // Never throw or stall DeepSeek Desktop if local hub is offline
    }
  };

  ctx.on('session/event', (session, event) => {
    try {
      if (!event || typeof event.type !== 'string') return;
      const depth = Number(session?.delegationDepth ?? session?.header?.delegationDepth ?? 0);
      if (depth > 0) return;

      const sessionId = String(session?.id ?? session?.sessionId ?? '').trim();
      if (!sessionId) return;
      const cwd = String(
        session?.cwd ?? session?.workingDirectory ?? session?.header?.cwd ?? ''
      ).trim();

      const base = { session_id: sessionId };
      if (cwd) base.cwd = cwd;
      const d = event.data && typeof event.data === 'object' ? event.data : {};

      switch (event.type) {
        case 'user/message': {
          const prompt = extractText(event.data);
          if (prompt) emit('UserPromptSubmit', { ...base, prompt });
          break;
        }
        case 'session/title': {
          const title = typeof event.data === 'string'
            ? event.data.trim()
            : String(d.title ?? d.name ?? '').trim();
          if (title) emit('SessionTitle', { ...base, prompt: title });
          break;
        }
        case 'turn/start': {
          emit('TurnStart', base);
          break;
        }
        case 'tool/call': {
          const toolName = String(d.name ?? d.toolName ?? '').trim();
          const toolInput = parseToolInput(d.arguments ?? d.input ?? d.args);
          emit('PreToolUse', {
            ...base,
            tool_name: toolName || undefined,
            tool_input: toolInput,
          });
          break;
        }
        case 'approval/asked': {
          const toolName = String(d.toolName ?? d.tool ?? d.name ?? '').trim();
          const reason = String(d.reason ?? d.description ?? d.summary ?? '').trim();
          const toolInput = parseToolInput(
            d.input ?? d.arguments ?? d.args ?? (d.command ? { command: d.command } : undefined)
          );
          emit('PermissionRequest', {
            ...base,
            tool_name: toolName || undefined,
            tool_input: toolInput,
            reason: reason || undefined,
          });
          break;
        }
        case 'approval/decided': {
          const outcome = String(d.outcome ?? d.decision ?? '').toLowerCase();
          const toolName = String(d.toolName ?? d.tool ?? d.name ?? '审批操作').trim();
          if (['rejected', 'denied', 'cancelled', 'canceled', 'unavailable'].includes(outcome)) {
            emit('PostToolUse', { ...base, tool_name: toolName, error: `审批未通过 (${outcome})` });
          } else {
            emit('PostToolUse', { ...base, tool_name: toolName });
          }
          break;
        }
        case 'tool/result': {
          const toolName = String(
            d.name ?? d.toolName ?? d.message?.name ?? d.message?.toolName ?? ''
          ).trim();
          const isErr = Boolean(d.isError || d.message?.isError || d.error);
          const errText = isErr ? extractError(d) || 'tool error' : undefined;
          emit('PostToolUse', {
            ...base,
            tool_name: toolName || undefined,
            error: errText,
          });
          break;
        }
        case 'turn/end': {
          const r = d.reason;
          const kind = String(
            typeof r === 'string' ? r : (r?.kind ?? r?.type ?? 'completed')
          ).toLowerCase();
          if (['error', 'failed', 'max-tokens', 'max_tokens', 'max-steps', 'max_steps'].includes(kind)) {
            const msg = extractError(r) || extractError(d) || kind;
            emit('Stop', { ...base, terminationReason: 'ERROR', error: msg });
          } else if (['cancelled', 'canceled', 'aborted', 'interrupted', 'user-cancelled', 'user_cancelled'].includes(kind)) {
            emit('Stop', { ...base, terminationReason: 'USER_CANCELED' });
          } else {
            emit('Stop', base);
          }
          break;
        }
        default:
          break;
      }
    } catch {
      // Never propagate observer errors into dsh
    }
  });
}
"#;

fn yaml_double_quote(s: &str) -> String {
    format!("\"{}\"", s.replace('\\', "\\\\").replace('"', "\\\""))
}

fn build_dsh_patch_block(plugin_path: &Path, host: &str, port: u16) -> String {
    let plugin_str = yaml_double_quote(&plugin_path.to_string_lossy());
    let host_str = yaml_double_quote(host);
    format!(
        "{DSH_PATCH_START}\n\
         - insert:\n\
         \x20\x20\x20\x20- id: {DSH_PLUGIN_ID}\n\
         \x20\x20\x20\x20\x20\x20name: {plugin_str}\n\
         \x20\x20\x20\x20\x20\x20config:\n\
         \x20\x20\x20\x20\x20\x20\x20\x20hubHost: {host_str}\n\
         \x20\x20\x20\x20\x20\x20\x20\x20hubPort: {port}\n\
         {DSH_PATCH_END}\n"
    )
}

fn strip_dsh_patch_block(raw: &str) -> (String, bool) {
    let mut out = String::with_capacity(raw.len());
    let mut inside = false;
    let mut removed = false;
    for line in raw.split_inclusive('\n') {
        let trimmed = line.trim();
        if trimmed == DSH_PATCH_START {
            inside = true;
            removed = true;
            continue;
        }
        if inside {
            if trimmed == DSH_PATCH_END {
                inside = false;
            }
            continue;
        }
        out.push_str(line);
    }
    (out, removed)
}

fn write_text_with_backup(path: &Path, content: &str) -> Result<Option<PathBuf>> {
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent)?;
    }
    let mut backup = None;
    if path.exists() {
        let mut bak_os = path.as_os_str().to_os_string();
        bak_os.push(".code-buddy.bak");
        let bak_path = PathBuf::from(bak_os);
        if !bak_path.exists() {
            fs::copy(path, &bak_path)?;
            backup = Some(bak_path);
        }
    }
    fs::write(path, content)?;
    Ok(backup)
}

pub fn install_dsh_hooks(dsh_home: &Path, host: &str, port: u16) -> Result<Option<PathBuf>> {
    let plugin_path = dsh_plugin_path(dsh_home);
    if let Some(parent) = plugin_path.parent() {
        fs::create_dir_all(parent)?;
    }
    fs::write(&plugin_path, DSH_MONITOR_PLUGIN_JS)?;

    let patch_path = dsh_home.join("cordis.patch.yml");
    let existing = if patch_path.exists() {
        fs::read_to_string(&patch_path)?
    } else {
        String::new()
    };
    let (cleaned, _) = strip_dsh_patch_block(&existing);

    // If existing file only contained comments and an empty flow sequence `[]`, drop the `[]` line
    // so our `- insert:` block forms a valid top-level YAML sequence.
    let non_comment_lines: Vec<&str> = cleaned
        .lines()
        .map(str::trim)
        .filter(|l| !l.is_empty() && !l.starts_with('#'))
        .collect();
    let base = if non_comment_lines.len() == 1 && non_comment_lines[0] == "[]" {
        let mut kept = String::new();
        for line in cleaned.split_inclusive('\n') {
            if line.trim() != "[]" {
                kept.push_str(line);
            }
        }
        kept
    } else {
        cleaned
    };

    let block = build_dsh_patch_block(&plugin_path, host, port);
    let mut final_content = base.trim_end_matches('\n').to_string();
    if !final_content.is_empty() {
        final_content.push('\n');
    }
    final_content.push_str(&block);

    write_text_with_backup(&patch_path, &final_content)
}

pub fn remove_dsh_hooks(dsh_home: &Path) -> Result<usize> {
    let mut removed = 0usize;
    let patch_path = dsh_home.join("cordis.patch.yml");
    if patch_path.exists() {
        let raw = fs::read_to_string(&patch_path)?;
        let (cleaned, had_block) = strip_dsh_patch_block(&raw);
        if had_block {
            let trimmed = cleaned.trim_end_matches('\n');
            let next_content = if trimmed.is_empty() {
                "[]\n".to_string()
            } else {
                format!("{trimmed}\n")
            };
            write_text_with_backup(&patch_path, &next_content)?;
            removed += 1;
        }
    }
    let plugin_path = dsh_plugin_path(dsh_home);
    if plugin_path.exists() {
        fs::remove_file(&plugin_path)?;
        removed += 1;
    }
    Ok(removed)
}

fn check_installed(agent: AgentKind, path: &Path) -> bool {
    if !path.exists() {
        return false;
    }
    let Ok(raw) = fs::read_to_string(path) else {
        return false;
    };
    match agent {
        AgentKind::Agy => raw.contains(AGY_HOOK_KEY),
        AgentKind::Dsh => {
            raw.contains(DSH_PLUGIN_ID)
                && path
                    .parent()
                    .map(|dir| dsh_plugin_path(dir).exists())
                    .unwrap_or(false)
        }
        AgentKind::Codex | AgentKind::Zcode | AgentKind::Claude => raw.contains(HOOK_MARKER),
    }
}

fn run_init(args: AgentInitArgs, global: &GlobalArgs) -> Result<()> {
    let home = home_dir()?;

    if args.status {
        let statuses: Vec<Value> = AgentKind::ALL
            .into_iter()
            .map(|a| {
                let p = config_path_for(a, &home);
                let installed = check_installed(a, &p);
                json!({
                    "agent": a.as_str(),
                    "name": a.display_name(),
                    "config_path": p.display().to_string(),
                    "installed": installed,
                })
            })
            .collect();

        if global.json {
            println!("{}", serde_json::to_string_pretty(&statuses).unwrap());
            return Ok(());
        }

        ui::section("Agent Hooks 配置状态");
        for item in statuses {
            let name = item["name"].as_str().unwrap_or("");
            let path = item["config_path"].as_str().unwrap_or("");
            let ok = item["installed"].as_bool().unwrap_or(false);
            let badge = if ok {
                "已配置".green().bold()
            } else {
                "未配置".dimmed()
            };
            println!("  {:<26} {}  {}", name, badge, path.dimmed());
        }
        return Ok(());
    }

    let mut targets = Vec::new();
    if args.all || args.codex {
        targets.push(AgentKind::Codex);
    }
    if args.all || args.zcode {
        targets.push(AgentKind::Zcode);
    }
    if args.all || args.agy {
        targets.push(AgentKind::Agy);
    }
    if args.all || args.claude {
        targets.push(AgentKind::Claude);
    }
    if args.all || args.dsh {
        targets.push(AgentKind::Dsh);
    }

    if targets.is_empty() {
        if args.remove {
            targets = AgentKind::ALL.to_vec();
        } else {
            return Err(CliError::Config(
                "请指定要初始化的 Agent，例如:\n  \
                 code-buddy agent init --codex\n  \
                 code-buddy agent init --zcode\n  \
                 code-buddy agent init --agy\n  \
                 code-buddy agent init --claude\n  \
                 code-buddy agent init --dsh\n  \
                 code-buddy agent init --all"
                    .into(),
            ));
        }
    }

    let bin = resolve_cli_bin(args.bin.as_deref());
    let mut results = Vec::new();

    for agent in &targets {
        let path = config_path_for(*agent, &home);
        if args.remove {
            let removed = match agent {
                AgentKind::Codex => remove_codex_hooks(&path)?,
                AgentKind::Zcode => remove_zcode_hooks(&path)?,
                AgentKind::Agy => remove_agy_hooks(&path)?,
                AgentKind::Claude => remove_claude_hooks(&path)?,
                AgentKind::Dsh => remove_dsh_hooks(&dsh_home_dir(&home))?,
            };
            results.push(json!({
                "agent": agent.as_str(),
                "action": "remove",
                "config_path": path.display().to_string(),
                "removed": removed,
            }));
            if !global.json {
                if removed > 0 {
                    ui::success(&format!(
                        "已卸载 {} 的 code-buddy Hooks ({})",
                        agent.display_name(),
                        path.display()
                    ));
                } else {
                    ui::info(&format!(
                        "{} 未发现 code-buddy Hooks ({})",
                        agent.display_name(),
                        path.display()
                    ));
                }
            }
        } else {
            let bak = match agent {
                AgentKind::Codex => install_codex_hooks(&path, &bin, &args.hub_host, args.hub_port)?,
                AgentKind::Zcode => install_zcode_hooks(&path, &bin, &args.hub_host, args.hub_port)?,
                AgentKind::Agy => install_agy_hooks(&path, &bin, &args.hub_host, args.hub_port)?,
                AgentKind::Claude => install_claude_hooks(&path, &bin, &args.hub_host, args.hub_port)?,
                AgentKind::Dsh => install_dsh_hooks(&dsh_home_dir(&home), &args.hub_host, args.hub_port)?,
            };
            results.push(json!({
                "agent": agent.as_str(),
                "action": "install",
                "config_path": path.display().to_string(),
                "backup_path": bak.as_ref().map(|p| p.display().to_string()),
                "endpoint": format!("http://{}:{}", args.hub_host, args.hub_port),
            }));
            if !global.json {
                ui::success(&format!(
                    "已初始化 {} Hooks → {}",
                    agent.display_name(),
                    path.display()
                ));
                if let Some(b) = bak {
                    ui::info(&format!("  原配置已备份至 {}", b.display()));
                }
            }
        }
    }

    if global.json {
        println!("{}", serde_json::to_string_pretty(&results).unwrap());
        return Ok(());
    }

    if !args.remove {
        println!();
        if targets.contains(&AgentKind::Codex) {
            ui::warn("Codex Desktop / CLI 提示: 请在 Codex 中执行 `/hooks`（或在 Settings → Hooks 界面）点击信任新增的 Hook，并重启一次 Codex Desktop 生效。");
        }
        if targets.contains(&AgentKind::Zcode) {
            ui::warn("ZCode Desktop / CLI 提示: 配置已写入 ~/.zcode/cli/config.json 的 hooks.events 且开启 enabled=true；请在 ZCode 中执行 `/reload` 或重启 ZCode Desktop（可在 Settings → Hooks 检查）。");
        }
        if targets.contains(&AgentKind::Claude) {
            ui::warn("Claude Desktop / Code 提示: 配置已写入 ~/.claude/settings.json（同时覆盖 Claude Desktop 的 Code 会话与 Claude Code CLI）；请重启会话或在会话中执行 `/hooks` 确认生效。");
        }
        if targets.contains(&AgentKind::Dsh) {
            let plugin_p = dsh_plugin_path(&dsh_home_dir(&home));
            ui::warn(&format!(
                "DeepSeek Desktop (dsh) 提示: 已生成零依赖观测插件 {} 并注册至 cordis.patch.yml；请重启一次 DeepSeek Harness / dsh 生效。",
                plugin_p.display()
            ));
        }
        let serve_hint = if args.hub_port == 17890 && args.hub_host == "127.0.0.1" {
            "code-buddy agent serve".to_string()
        } else {
            format!(
                "code-buddy agent serve --hub-host {} --hub-port {}",
                args.hub_host, args.hub_port
            )
        };
        ui::info(&format!(
            "默认不开启后台服务；需要推送到 Note 4 桌面 2 时运行: {}",
            serve_hint.cyan().bold()
        ));
    }

    Ok(())
}

// ============================================================================
// 2. `code-buddy agent emit` — Ultra-fast Non-blocking Hook Forwarder
// ============================================================================

async fn run_emit(args: AgentEmitArgs) -> Result<()> {
    let mut body = Vec::new();
    if !std::io::stdin().is_terminal() {
        let mut limited = std::io::stdin().take(256 * 1024);
        let _ = limited.read_to_end(&mut body);
    }
    if body.is_empty() {
        body = b"{}".to_vec();
    }

    // Fire with a very tight timeout (350ms) and bypass any system HTTP proxy so
    // an offline local hub fails in <5ms and never stalls the agent loop.
    let url = format!(
        "http://{}:{}/hook/{}?event={}",
        args.hub_host, args.hub_port, args.agent, args.event
    );
    if let Ok(client) = reqwest::Client::builder()
        .no_proxy()
        .connect_timeout(Duration::from_millis(200))
        .timeout(Duration::from_millis(350))
        .build()
    {
        let _ = client
            .post(&url)
            .header("Content-Type", "application/json")
            .body(body)
            .send()
            .await;
    }

    if let Some(out) = args.stdout_json {
        println!("{out}");
    }
    Ok(())
}

// ============================================================================
// 3. Multi-Agent State Machine + `code-buddy agent serve`
// ============================================================================

#[derive(Debug, Clone)]
pub struct AgentTaskRecord {
    pub key: String,
    pub agent: AgentKind,
    pub session_id: String,
    pub title: String,
    pub status: TaskStatus,
    pub detail: String,
    pub started_at: Instant,
    pub frozen_elapsed_sec: Option<u32>,
    pub updated_at: Instant,
}

impl AgentTaskRecord {
    fn elapsed_sec(&self, now: Instant) -> u32 {
        if let Some(sec) = self.frozen_elapsed_sec {
            return sec;
        }
        now.saturating_duration_since(self.started_at).as_secs() as u32
    }
}

pub struct AgentHubState {
    tasks: HashMap<String, AgentTaskRecord>,
    ignored_sessions: HashMap<String, Instant>,
    done_ttl: Duration,
    pending_reset_page: bool,
}

impl AgentHubState {
    pub fn new(done_ttl: Duration) -> Self {
        Self {
            tasks: HashMap::new(),
            ignored_sessions: HashMap::new(),
            done_ttl,
            pending_reset_page: false,
        }
    }

    pub fn load_demo_tasks(&mut self) {
        let now = Instant::now();
        let demos = [
            (AgentKind::Codex,  "demo-1", "重构全链路多通道蓝牙 BLE GATT 分包重传与断线自动恢复状态机", TaskStatus::Approval, "等待审批: git push --force-with-lease origin feat/ble-chunk-retransmit-v2", 258u64),
            (AgentKind::Claude, "demo-2", "审查多 Agent 聚合协议兼容性与 Hook 并发安全边界", TaskStatus::Confirm,  "待确认: 是否为 Claude Desktop 同时启用 Notification 兜底监听？", 142),
            (AgentKind::Dsh,    "demo-3", "验证 DeepSeek Desktop Cordis 观测插件异常断连恢复", TaskStatus::Error,    "异常中断: upstream API gateway connection reset by peer (502)", 94),
            (AgentKind::Agy,    "demo-4", "设计 Agent 任务看板桌面原型与 1bpp 图标规范", TaskStatus::Running, "正在生成 claude/dsh 24x24 1bpp 像素资产", 485),
            (AgentKind::Zcode,  "demo-5", "重构 cli stream WebSocket 心跳与退避重连", TaskStatus::Running, "正在运行 cargo test --release -- --nocapture", 340),
            (AgentKind::Dsh,    "demo-6", "优化 DeepSeek Harness 会话标题提取与子 Agent 过滤", TaskStatus::Running, "执行: cargo test agent::tests", 215),
            (AgentKind::Claude, "demo-7", "补充 n4p 插件 CRC32 单元测试与边界用例验证", TaskStatus::Running, "编辑 cli/src/n4p.rs 校验逻辑", 162),
            (AgentKind::Codex,  "demo-8", "排查 Mac mDNS 偶发发现延迟", TaskStatus::Running, "检查 _codebuddy._tcp.local. 广播 TTL", 78),
            (AgentKind::Agy,    "demo-9", "更新桌面 2 工厂内置 .n4p 头文件", TaskStatus::Done, "已输出 default_desktop2_n4p.h", 134),
            (AgentKind::Zcode,  "demo-10", "更新 README_zh 与 CLI 使用说明", TaskStatus::Done, "已完成文档同步", 52),
        ];

        for (agent, sid, title, status, detail, sec) in demos {
            let key = format!("{}:{sid}", agent.as_str());
            let started = now.checked_sub(Duration::from_secs(sec)).unwrap_or(now);
            self.tasks.insert(
                key.clone(),
                AgentTaskRecord {
                    key,
                    agent,
                    session_id: sid.into(),
                    title: title.into(),
                    status,
                    detail: format!("{} · {detail}", agent.short_label()),
                    started_at: started,
                    frozen_elapsed_sec: if status.is_ticking() { None } else { Some(sec as u32) },
                    updated_at: now,
                },
            );
        }
        self.pending_reset_page = true;
    }

    pub fn prune_expired(&mut self, now: Instant) -> bool {
        let before = self.tasks.len();
        let ttl = self.done_ttl;
        self.tasks.retain(|_, t| {
            if t.status == TaskStatus::Done {
                now.saturating_duration_since(t.updated_at) <= ttl
            } else {
                true
            }
        });
        // Auto-clear all completed tasks when total count exceeds 12.
        if self.tasks.len() > AUTO_PRUNE_DONE_THRESHOLD {
            self.tasks.retain(|_, t| t.status != TaskStatus::Done);
        }
        self.ignored_sessions
            .retain(|_, ts| now.saturating_duration_since(*ts) <= IGNORED_SESSION_TTL);
        self.tasks.len() != before
    }

    pub fn clear(&mut self, all: bool) {
        if all {
            self.tasks.clear();
            self.ignored_sessions.clear();
        } else {
            self.tasks.retain(|_, t| t.status != TaskStatus::Done);
        }
        self.pending_reset_page = true;
    }

    pub fn ingest_hook(
        &mut self,
        agent: AgentKind,
        event_hint: &str,
        payload: &Value,
    ) -> IngestOutcome {
        let now = Instant::now();
        self.ignored_sessions
            .retain(|_, ts| now.saturating_duration_since(*ts) <= IGNORED_SESSION_TTL);

        let event = first_str(payload, &["hookEventName", "hook_event_name", "event"])
            .unwrap_or(event_hint);

        let session_id = first_str(
            payload,
            &[
                "conversationId",
                "conversation_id",
                "session_id",
                "sessionId",
                "thread_id",
                "threadId",
            ],
        )
        .map(|s| s.to_string())
        .unwrap_or_else(|| {
            extract_cwd(payload)
                .map(|p| format!("cwd:{p}"))
                .unwrap_or_else(|| "default".to_string())
        });

        let key = format!("{}:{session_id}", agent.as_str());
        let project_name = extract_cwd(payload)
            .and_then(|p| Path::new(p).file_name().and_then(|n| n.to_str()))
            .map(|s| s.to_string());

        let raw_prompt = extract_raw_prompt(payload);
        let prompt_title = raw_prompt.map(|raw| compact_one_line(raw, 48));

        // 0. Claude Code / Desktop subagent hooks carry `agent_id` while sharing the main
        //    conversation's `session_id`. Ignore them without poisoning `ignored_sessions`.
        if agent == AgentKind::Claude && has_claude_subagent_marker(payload) {
            return IngestOutcome::Ignored(format!(
                "[{}] 忽略子 Agent 回调事件 ({event})",
                agent.short_label()
            ));
        }

        // 1. Filter out app-generated / internal / background / subagent sessions across
        //    Codex Desktop, ZCode, Antigravity, Claude, and DSH (e.g. Codex Desktop's post-turn
        //    "This is an app-generated request for a suggested..." helper conversation).
        if let Some(reason) = detect_internal_hook_reason(payload, raw_prompt) {
            if !self.tasks.contains_key(&key) {
                self.ignored_sessions.insert(key.clone(), now);
            }
            return IngestOutcome::Ignored(format!(
                "[{}] 忽略内置/非用户请求 ({event}): {reason}",
                agent.short_label()
            ));
        }

        // 2. If this session was already marked internal/synthetic, ignore follow-up events
        //    unless a genuine user prompt explicitly arrives on this session.
        if self.ignored_sessions.contains_key(&key) {
            let revived_by_user_prompt = matches!(
                event,
                "UserPromptSubmit" | "PreInvocation" | "PreModelRequest"
            ) && raw_prompt.is_some();
            if revived_by_user_prompt {
                self.ignored_sessions.remove(&key);
            } else {
                return IngestOutcome::Ignored(format!(
                    "[{}] 忽略已过滤会话的后续事件 ({event})",
                    agent.short_label()
                ));
            }
        }

        // 2.5 Metadata-only title updates (e.g. DSH `session/title`) refine an existing card's
        //     title without materializing phantom cards or touching status/timers.
        if event == "SessionTitle" {
            if let Some(record) = self.tasks.get_mut(&key) {
                if let Some(t) = prompt_title.filter(|s| !s.is_empty()) {
                    record.title = t;
                    record.updated_at = now;
                    return IngestOutcome::Updated(format!(
                        "[{}] 更新标题 -> {}",
                        agent.short_label(),
                        record.title
                    ));
                }
            }
            return IngestOutcome::Ignored(format!(
                "[{}] 忽略未激活会话的标题更新 ({event})",
                agent.short_label()
            ));
        }

        // 3. Do not materialize empty/phantom task cards on bare `SessionStart` (e.g. opening
        //    an idle composer tab or pre-warming an internal helper thread), empty
        //    `UserPromptSubmit`, orphan `Stop` / `SessionEnd` / `TurnStart` events without a user
        //    prompt, or Codex Desktop internal background threads lacking both prompt and cwd
        //    (which previously fell back to the placeholder title "Codex 任务").
        if !self.tasks.contains_key(&key) && prompt_title.is_none() {
            if matches!(
                event,
                "SessionStart" | "TurnStart" | "UserPromptSubmit" | "Stop" | "StopFailure" | "SessionEnd"
            ) {
                return IngestOutcome::Ignored(format!(
                    "[{}] 忽略无用户输入的会话事件 ({event})",
                    agent.short_label()
                ));
            }
            if agent == AgentKind::Codex && project_name.is_none() {
                self.ignored_sessions.insert(key.clone(), now);
                return IngestOutcome::Ignored(format!(
                    "[{}] 忽略无提示词与工作区的内部任务 ({event})",
                    agent.short_label()
                ));
            }
        }

        if agent == AgentKind::Codex && prompt_title.as_deref() == Some("Codex 任务") {
            if !self.tasks.contains_key(&key) {
                self.ignored_sessions.insert(key.clone(), now);
            }
            return IngestOutcome::Ignored(format!(
                "[{}] 忽略内部占位标题任务 ({event}): Codex 任务",
                agent.short_label()
            ));
        }

        let tool_name = extract_tool_name(payload);
        let tool_summary = extract_tool_summary(payload);
        let err_msg = first_str(payload, &["error", "error_message", "error_details", "reason"]);
        let term_reason = first_str(payload, &["terminationReason", "termination_reason"]);
        let is_interrupt = payload
            .get("is_interrupt")
            .and_then(|v| v.as_bool())
            .unwrap_or(false);

        let prev_status = self.tasks.get(&key).map(|t| t.status);

        // Determine new status & human-readable detail line
        let (new_status, detail_body) = match event {
            "PermissionRequest" => {
                let target = tool_summary
                    .clone()
                    .or_else(|| err_msg.map(|s| compact_one_line(s, 48)))
                    .or_else(|| tool_name.clone())
                    .unwrap_or_else(|| "权限操作".into());
                (TaskStatus::Approval, format!("等待审批: {target}"))
            }
            "Notification" => {
                let ntype = first_str(payload, &["notification_type", "notificationType"])
                    .unwrap_or("")
                    .to_ascii_lowercase();
                let msg = first_str(payload, &["message", "title"])
                    .map(|s| compact_one_line(s, 48));
                match ntype.as_str() {
                    "permission_prompt" => (
                        TaskStatus::Approval,
                        format!(
                            "等待审批: {}",
                            msg.unwrap_or_else(|| "需要确认工具权限".into())
                        ),
                    ),
                    "elicitation_dialog" => (
                        TaskStatus::Confirm,
                        format!(
                            "待确认: {}",
                            msg.unwrap_or_else(|| "需要用户输入确认".into())
                        ),
                    ),
                    _ => {
                        return IngestOutcome::Ignored(format!(
                            "[{}] 忽略非交互通知 ({})",
                            agent.short_label(),
                            if ntype.is_empty() { "unknown" } else { &ntype }
                        ));
                    }
                }
            }
            "PreToolUse" => {
                let tn = tool_name.as_deref().unwrap_or("");
                if is_question_tool(tn) {
                    let q = extract_question_preview(payload)
                        .unwrap_or_else(|| "LLM 提问等待回复".into());
                    (TaskStatus::Confirm, format!("待确认: {q}"))
                } else {
                    let target = tool_summary
                        .clone()
                        .or_else(|| tool_name.clone())
                        .unwrap_or_else(|| "工具执行中".into());
                    (TaskStatus::Running, format!("执行: {target}"))
                }
            }
            "PostToolUse" => {
                if let Some(err) = err_msg.filter(|s| !s.is_empty()) {
                    (TaskStatus::Running, format!("工具返回错误: {}", compact_one_line(err, 36)))
                } else {
                    let target = tool_name.unwrap_or_else(|| "工具".into());
                    (TaskStatus::Running, format!("已完成 {target}，继续思考"))
                }
            }
            "PostToolUseFailure" => {
                let msg = err_msg
                    .map(|s| compact_one_line(s, 36))
                    .or_else(|| tool_name.map(|t| format!("{t} 执行失败")))
                    .unwrap_or_else(|| "工具执行异常".into());
                if is_interrupt {
                    (TaskStatus::Error, format!("执行中断: {msg}"))
                } else {
                    (TaskStatus::Error, format!("异常: {msg}"))
                }
            }
            "Interrupt" => (TaskStatus::Error, "任务被中断".to_string()),
            "StopFailure" => {
                let reason = err_msg
                    .filter(|s| !s.is_empty())
                    .map(|s| compact_one_line(s, 36))
                    .unwrap_or_else(|| "API 或网络异常".into());
                (TaskStatus::Error, format!("异常中断: {reason}"))
            }
            "Stop" => {
                let tr = term_reason.unwrap_or("");
                if tr == "ERROR"
                    || tr == "MAX_INVOCATIONS"
                    || tr == "MAX_TOKEN_BUDGET_EXCEEDED"
                    || err_msg.map(|s| !s.is_empty()).unwrap_or(false)
                {
                    let reason = err_msg
                        .filter(|s| !s.is_empty())
                        .map(|s| compact_one_line(s, 36))
                        .unwrap_or_else(|| {
                            if tr.is_empty() {
                                "异常中断".into()
                            } else {
                                tr.to_string()
                            }
                        });
                    (TaskStatus::Error, format!("异常中断: {reason}"))
                } else if tr == "USER_CANCELED" {
                    (TaskStatus::Error, "已取消执行".to_string())
                } else {
                    (TaskStatus::Done, "回合已完成".to_string())
                }
            }
            "SessionEnd" => (TaskStatus::Done, "会话已结束".to_string()),
            "SessionStart" => (TaskStatus::Running, "会话已启动".to_string()),
            "UserPromptSubmit" | "TurnStart" | "PreInvocation" | "PreModelRequest" => {
                (TaskStatus::Running, "模型思考与规划中".to_string())
            }
            "PostInvocation" | "PostModelRequest" => {
                (TaskStatus::Running, "处理模型响应中".to_string())
            }
            _ => (TaskStatus::Running, format!("事件: {event}")),
        };

        let entered_urgent = new_status.is_urgent() && prev_status != Some(new_status);
        if entered_urgent {
            self.pending_reset_page = true;
        }

        let record = self.tasks.entry(key.clone()).or_insert_with(|| {
            let fallback_title = prompt_title
                .clone()
                .or_else(|| project_name.clone())
                .unwrap_or_else(|| format!("{} 任务", agent.short_label()));
            AgentTaskRecord {
                key: key.clone(),
                agent,
                session_id: session_id.clone(),
                title: fallback_title,
                status: new_status,
                detail: String::new(),
                started_at: now,
                frozen_elapsed_sec: None,
                updated_at: now,
            }
        });

        // Update title whenever we get a fresh user prompt
        if let Some(t) = prompt_title {
            if !t.is_empty() {
                record.title = t;
            }
        }

        // Reset/freeze elapsed clock cleanly on lifecycle boundaries
        let restarting_turn = matches!(
            event,
            "UserPromptSubmit" | "TurnStart" | "SessionStart"
        ) || (matches!(event, "PreInvocation")
            && matches!(prev_status, Some(TaskStatus::Done) | Some(TaskStatus::Error)));

        if restarting_turn {
            record.started_at = now;
            record.frozen_elapsed_sec = None;
        } else if !new_status.is_ticking() {
            let frozen = record.elapsed_sec(now);
            record.frozen_elapsed_sec = Some(frozen);
        } else if record.frozen_elapsed_sec.is_some() {
            // Resuming from frozen state: keep accumulated seconds seamlessly
            let prev_sec = record.frozen_elapsed_sec.unwrap_or(0);
            record.started_at = now
                .checked_sub(Duration::from_secs(prev_sec as u64))
                .unwrap_or(now);
            record.frozen_elapsed_sec = None;
        }

        record.status = new_status;
        record.detail = format!("{} · {detail_body}", agent.short_label());
        record.updated_at = now;

        let summary = format!(
            "[{}] {} -> {} ({})",
            agent.short_label(),
            record.title,
            new_status.label_zh(),
            event
        );
        if self.tasks.len() > AUTO_PRUNE_DONE_THRESHOLD {
            self.tasks.retain(|_, t| t.status != TaskStatus::Done);
        }
        IngestOutcome::Updated(summary)
    }

    pub fn build_device_payload(
        &mut self,
        plugin_id: &str,
        slot: Option<usize>,
        ttl_sec: u64,
        hub_online: bool,
    ) -> Value {
        let now = Instant::now();
        self.prune_expired(now);

        let mut list: Vec<&AgentTaskRecord> = self.tasks.values().collect();
        list.sort_by(|a, b| {
            a.status
                .priority()
                .cmp(&b.status.priority())
                .then_with(|| b.elapsed_sec(now).cmp(&a.elapsed_sec(now)))
                .then_with(|| b.updated_at.cmp(&a.updated_at))
        });

        let total = list.len();
        let urgent_count = list.iter().filter(|t| t.status.is_urgent()).count();
        let running_count = list.iter().filter(|t| t.status == TaskStatus::Running).count();

        let (summary_pill, summary_urgent, summary_meta) = if !hub_online {
            ("未连接 HUB".to_string(), "0", "需运行 CLI 启动聚合服务".to_string())
        } else if urgent_count > 0 {
            let meta = if running_count > 0 {
                format!("执行中 {running_count} · 共 {total} 任务")
            } else {
                format!("共 {total} 项任务")
            };
            (format!("! 需处理 {urgent_count}"), "1", meta)
        } else if running_count > 0 {
            (format!("执行中 {running_count}"), "0", "全部运行正常".to_string())
        } else if total > 0 {
            (format!("已完成 {total}"), "0", "暂无待处理项".to_string())
        } else {
            ("空闲监听中".to_string(), "0", "等待 Agent 任务事件".to_string())
        };

        let count_codex = list.iter().filter(|t| t.agent == AgentKind::Codex).count();
        let count_agy = list.iter().filter(|t| t.agent == AgentKind::Agy).count();
        let count_zcode = list.iter().filter(|t| t.agent == AgentKind::Zcode).count();
        let count_claude = list.iter().filter(|t| t.agent == AgentKind::Claude).count();
        let count_dsh = list.iter().filter(|t| t.agent == AgentKind::Dsh).count();

        let footer_left = if !hub_online {
            "支持: Codex/AGY/ZCode/Claude/DSH".to_string()
        } else if total == 0 {
            "Hooks 就绪 · 按需推送".to_string()
        } else {
            let mut parts = Vec::new();
            if count_codex > 0 {
                parts.push(format!("Codex {count_codex}"));
            }
            if count_agy > 0 {
                parts.push(format!("AGY {count_agy}"));
            }
            if count_zcode > 0 {
                parts.push(format!("ZCode {count_zcode}"));
            }
            if count_claude > 0 {
                parts.push(format!("Claude {count_claude}"));
            }
            if count_dsh > 0 {
                parts.push(format!("DSH {count_dsh}"));
            }
            parts.join("  ")
        };

        let footer_right = if !hub_online {
            "离线待命".to_string()
        } else if urgent_count > 0 {
            format!("请回桌面处理 {urgent_count} 项")
        } else if running_count > 0 {
            "自动监控中".to_string()
        } else {
            "全部就绪".to_string()
        };

        let items: Vec<Value> = if hub_online {
            list.into_iter()
                .take(MAX_PUSH_ITEMS)
                .map(|t| {
                    json!({
                        "id": t.key,
                        "agent": t.agent.as_str(),
                        "title": t.title,
                        "status": t.status.as_str(),
                        "status_label": t.status.label_zh(),
                        "detail": t.detail,
                        "elapsed_sec": t.elapsed_sec(now),
                        "ticking": t.status.is_ticking(),
                        "urgent": if t.status.is_urgent() { "1" } else { "0" },
                        "filled": if t.status.is_filled_pill() { "1" } else { "0" },
                    })
                })
                .collect()
        } else {
            Vec::new()
        };

        let reset_page = std::mem::take(&mut self.pending_reset_page);

        let mut payload = json!({
            "plugin_id": plugin_id,
            "replace_vars": true,
            "page_size": 4,
            "ttl_sec": if hub_online { ttl_sec } else { 1 },
            "reset_page": reset_page,
            "vars": {
                "agent.hub_online": if hub_online { "1" } else { "0" },
                "agent.summary_pill": summary_pill,
                "agent.summary_urgent": summary_urgent,
                "agent.summary_meta": summary_meta,
                "agent.footer_left": footer_left,
                "agent.footer_right": footer_right,
            },
            "items": items,
        });

        if let Some(s) = slot {
            payload["slot"] = json!(s);
        }
        payload
    }
}

fn is_question_tool(name: &str) -> bool {
    let lower = name.to_ascii_lowercase();
    lower == "ask_question"
        || lower == "request_user_input"
        || lower.starts_with("ask_user")
        || lower == "askuserquestion"
}

fn first_str<'a>(val: &'a Value, keys: &[&str]) -> Option<&'a str> {
    for k in keys {
        if let Some(s) = val.get(*k).and_then(|v| v.as_str()) {
            let trimmed = s.trim();
            if !trimmed.is_empty() {
                return Some(trimmed);
            }
        }
    }
    None
}

fn extract_cwd(val: &Value) -> Option<&str> {
    if let Some(c) = first_str(val, &["cwd", "working_directory", "workspace"]) {
        return Some(c);
    }
    val.get("workspacePaths")
        .and_then(|v| v.as_array())
        .and_then(|a| a.first())
        .and_then(|v| v.as_str())
}

fn extract_raw_prompt(val: &Value) -> Option<&str> {
    first_str(
        val,
        &["lastUserInput", "prompt", "user_prompt", "userPrompt", "input"],
    )
}

fn has_claude_subagent_marker(payload: &Value) -> bool {
    for key in [
        "agent_id",
        "agentId",
        "agent_transcript_path",
        "agentTranscriptPath",
    ] {
        if let Some(v) = payload.get(key).and_then(|v| v.as_str()) {
            if !v.trim().is_empty() {
                return true;
            }
        }
    }
    false
}

/// Detect whether a hook payload belongs to an app-generated, background, compaction,
/// or subagent utility request rather than a user-initiated conversation.
fn detect_internal_hook_reason(payload: &Value, raw_prompt: Option<&str>) -> Option<String> {
    // 0. DSH delegated subagent depth (> 0)
    for key in ["delegationDepth", "delegation_depth"] {
        if payload.get(key).and_then(|v| v.as_u64()).unwrap_or(0) > 0 {
            return Some(format!("subagent ({key}>0)"));
        }
    }

    // 1. Explicit boolean flags for internal/background/subagent/app-generated requests
    for key in [
        "is_internal",
        "isInternal",
        "internal",
        "is_background",
        "isBackground",
        "background",
        "is_subagent",
        "isSubagent",
        "app_generated",
        "appGenerated",
        "is_app_generated",
        "isAppGenerated",
        "ephemeral",
        "is_ephemeral",
        "isEphemeral",
    ] {
        if payload.get(key).and_then(|v| v.as_bool()) == Some(true) {
            return Some(format!("payload.{key}=true"));
        }
    }

    // 2. Explicit parent/subagent linkage fields (ZCode / Claude-style / AGY subagents)
    for key in [
        "parent_session_id",
        "parentSessionId",
        "parent_conversation_id",
        "parentConversationId",
        "parent_thread_id",
        "parentThreadId",
        "subagent_id",
        "subagentId",
        "subagent_type",
        "subagentType",
    ] {
        if let Some(v) = payload.get(key).and_then(|v| v.as_str()) {
            if !v.trim().is_empty() {
                return Some(format!("subagent ({key})"));
            }
        }
    }

    // 3. Structured source / origin / session-type markers
    for key in [
        "source",
        "origin",
        "initiator",
        "trigger",
        "session_type",
        "sessionType",
        "request_source",
        "requestSource",
    ] {
        if let Some(v) = payload.get(key).and_then(|v| v.as_str()) {
            let lower = v.trim().to_ascii_lowercase();
            if matches!(
                lower.as_str(),
                "app"
                    | "app_generated"
                    | "app-generated"
                    | "internal"
                    | "system"
                    | "background"
                    | "subagent"
                    | "suggestion"
                    | "suggested_prompt"
                    | "title"
                    | "title_generation"
                    | "compact"
                    | "compaction"
                    | "auto_compact"
                    | "memory"
                    | "warmup"
                    | "ephemeral"
                    | "synthetic"
                    | "automation"
                    | "cron"
                    | "scheduled"
            ) {
                return Some(format!("{key}={v}"));
            }
        }
    }

    // 4. Known app-generated / synthetic prompt boilerplate prefixes
    if let Some(raw) = raw_prompt {
        if is_internal_prompt_text(raw) {
            return Some(compact_one_line(raw, 42));
        }
    }

    None
}

fn is_internal_prompt_text(raw: &str) -> bool {
    let trimmed = raw.trim();
    if trimmed.is_empty() {
        return false;
    }
    let lower = trimmed.to_ascii_lowercase();

    // Exact warmup probes used by subagent runtimes
    if lower == "warmup" {
        return true;
    }

    const INTERNAL_PREFIXES: &[&str] = &[
        // Codex Desktop app-generated helper conversations (suggested follow-ups, titles, summaries)
        "this is an app-generated request",
        "app-generated request",
        "generate a concise, single-line task title",
        "generate a concise title for",
        "generate a short title for",
        "generate a title for this",
        "create a concise title for",
        "write a concise, 2-5 word title",
        "generate a 2-5 word title",
        "suggest 1-3 concise follow-up",
        "generate suggested follow-up",
        // ZCode / Claude Code / Antigravity internal system / command wrappers
        "<local-command-caveat>",
        "<system_message>",
        "<system-reminder>",
        "[message] timestamp=",
    ];

    INTERNAL_PREFIXES.iter().any(|prefix| lower.starts_with(prefix))
}

fn extract_tool_name(val: &Value) -> Option<String> {
    if let Some(s) = first_str(val, &["tool_name", "toolName"]) {
        return Some(s.to_string());
    }
    val.get("toolCall")
        .and_then(|tc| tc.get("name"))
        .and_then(|n| n.as_str())
        .map(|s| s.to_string())
}

fn extract_tool_summary(val: &Value) -> Option<String> {
    let args = val
        .get("tool_input")
        .or_else(|| val.get("toolInput"))
        .or_else(|| val.get("toolCall").and_then(|tc| tc.get("args")));

    if let Some(a) = args {
        if let Some(cmd) = first_str(a, &["CommandLine", "command", "cmd"]) {
            return Some(compact_one_line(cmd, 56));
        }
        if let Some(path) = first_str(a, &["Path", "file_path", "filePath", "path"]) {
            let base = Path::new(path)
                .file_name()
                .and_then(|n| n.to_str())
                .unwrap_or(path);
            return Some(compact_one_line(base, 48));
        }
        if let Some(detail) = first_str(a, &["description", "pattern", "query", "url"]) {
            return Some(compact_one_line(detail, 48));
        }
    }
    None
}

fn extract_question_preview(val: &Value) -> Option<String> {
    let args = val
        .get("tool_input")
        .or_else(|| val.get("toolCall").and_then(|tc| tc.get("args")))?;
    if let Some(q) = args
        .get("questions")
        .and_then(|v| v.as_array())
        .and_then(|arr| arr.first())
        .and_then(|item| item.get("question"))
        .and_then(|s| s.as_str())
    {
        return Some(compact_one_line(q, 48));
    }
    first_str(args, &["question", "prompt", "message"]).map(|s| compact_one_line(s, 48))
}

fn compact_one_line(s: &str, max_chars: usize) -> String {
    let clean: String = s
        .lines()
        .map(str::trim)
        .filter(|l| !l.is_empty())
        .collect::<Vec<_>>()
        .join(" ");
    let mut out = String::new();
    for (idx, ch) in clean.chars().enumerate() {
        if idx >= max_chars {
            out.push_str("...");
            break;
        }
        out.push(ch);
    }
    out
}

async fn run_serve(args: AgentServeArgs, global: &GlobalArgs) -> Result<()> {
    let bind_addr = format!("{}:{}", args.hub_host, args.hub_port);
    let listener = TcpListener::bind(&bind_addr).await.map_err(|e| {
        CliError::Config(format!("无法监听本地聚合服务地址 {bind_addr}: {e}"))
    })?;

    let hub_state = Arc::new(Mutex::new(AgentHubState::new(Duration::from_secs(
        args.done_ttl.max(10),
    ))));
    if args.demo {
        hub_state.lock().await.load_demo_tasks();
    }

    let push_notify = Arc::new(Notify::new());
    let (ws_tx, _) = broadcast::channel::<String>(64);

    let ttl_sec = args.heartbeat.saturating_mul(2).saturating_add(20).max(45);

    ui::section("Agent 本地状态聚合服务 (Hub)");
    ui::kv("HTTP Hook 入口", format!("http://{bind_addr}/hook/{{codex|zcode|agy|claude|dsh}}"));
    ui::kv("状态查询 API", format!("http://{bind_addr}/status"));
    ui::kv("WebSocket 广播", format!("ws://{bind_addr}/ws"));
    ui::kv(
        "设备桌面推送",
        if args.no_device {
            "已禁用 (--no-device)".dimmed().to_string()
        } else {
            format!(
                "已启用 → 插件 {} (心跳 {}s, 设备本地 15s 自动计时)",
                args.plugin_id, args.heartbeat
            )
        },
    );
    if args.demo {
        ui::info("已预置 10 条示例任务（3 页），可直接在设备上短按 UP / DOWN 体验翻页。");
    }
    ui::info("按 Ctrl+C 停止服务。");
    println!();

    // Spawn device pusher task
    let pusher_handle = if !args.no_device {
        let state_c = Arc::clone(&hub_state);
        let notify_c = Arc::clone(&push_notify);
        let ws_tx_c = ws_tx.clone();
        let global_c = global.clone();
        let plugin_id = args.plugin_id.clone();
        let slot = args.slot;
        let heartbeat = Duration::from_secs(args.heartbeat.max(10));

        Some(tokio::spawn(async move {
            let mut transport_opt = None;
            let mut last_clear_done_gen: Option<u64> = None;
            let mut ticker = tokio::time::interval(heartbeat);
            ticker.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Delay);

            // Immediate initial push so Note 4 shows HUB online right away
            notify_c.notify_one();

            loop {
                tokio::select! {
                    _ = notify_c.notified() => {
                        // Coalesce bursty hook events within 150ms into a single e-paper refresh
                        tokio::time::sleep(Duration::from_millis(150)).await;
                    }
                    _ = ticker.tick() => {}
                }

                if transport_opt.is_none() {
                    match connect_active_transport(&global_c).await {
                        Ok((profile, t)) => {
                            let _ = t.set_cli_connected(true).await;
                            ui::success(&format!(
                                "已连接设备 ({} · {})，开始推送 Agent 看板",
                                profile.transport,
                                t.endpoint_label()
                            ));
                            transport_opt = Some(t);
                            last_clear_done_gen = None;
                        }
                        Err(e) => {
                            ui::warn(&format!("等待设备连接 ({e})，下次心跳自动重试..."));
                            continue;
                        }
                    }
                }

                let payload = {
                    let mut st = state_c.lock().await;
                    st.build_device_payload(&plugin_id, slot, ttl_sec, true)
                };

                if let Some(t) = transport_opt.as_ref() {
                    match t.push_desktop_data(&payload).await {
                        Ok(res) => {
                            if let Some(dev_gen) =
                                res.get("clear_done_gen").and_then(|v| v.as_u64())
                            {
                                let prev = last_clear_done_gen.unwrap_or(dev_gen);
                                last_clear_done_gen = Some(dev_gen);
                                if dev_gen > prev {
                                    let updated = {
                                        let mut st = state_c.lock().await;
                                        st.clear(false);
                                        st.build_device_payload(&plugin_id, slot, ttl_sec, true)
                                    };
                                    let _ = ws_tx_c.send(updated.to_string());
                                    ui::info("同步设备端双击 OK：已清理本地已完成任务");
                                }
                            }
                            let cnt = res
                                .get("item_count")
                                .and_then(|v| v.as_u64())
                                .unwrap_or(0);
                            let sl = res.get("slot").and_then(|v| v.as_u64()).unwrap_or(0);
                            let ts = Local::now().format("%H:%M:%S");
                            println!(
                                "{} {} 桌面 {} 已同步 ({} 条任务)",
                                format!("[{ts}]").dimmed(),
                                "PUSH".cyan().bold(),
                                sl,
                                cnt
                            );
                        }
                        Err(e) => {
                            ui::warn(&format!("推送到设备失败 ({e})，将自动重连..."));
                            transport_opt = None;
                        }
                    }
                }
            }
        }))
    } else {
        None
    };

    // Main HTTP + WebSocket accept loop with clean Ctrl+C shutdown
    let shutdown = tokio::signal::ctrl_c();
    tokio::pin!(shutdown);

    loop {
        tokio::select! {
            _ = &mut shutdown => {
                println!();
                ui::info("正在关闭 Agent 聚合服务...");
                break;
            }
            accepted = listener.accept() => {
                let Ok((stream, _peer)) = accepted else { continue };
                let state_c = Arc::clone(&hub_state);
                let notify_c = Arc::clone(&push_notify);
                let ws_tx_c = ws_tx.clone();
                let plugin_id = args.plugin_id.clone();
                let slot = args.slot;
                tokio::spawn(async move {
                    let _ = handle_http_or_ws(
                        stream,
                        state_c,
                        notify_c,
                        ws_tx_c,
                        plugin_id,
                        slot,
                        ttl_sec,
                    )
                    .await;
                });
            }
        }
    }

    if let Some(h) = pusher_handle {
        h.abort();
    }

    // Best-effort offline push so Note 4 immediately reflects HUB offline
    if !args.no_device {
        if let Ok((_, t)) = connect_active_transport(global).await {
            let offline_payload = {
                let mut st = hub_state.lock().await;
                st.build_device_payload(&args.plugin_id, args.slot, 1, false)
            };
            let _ = t.push_desktop_data(&offline_payload).await;
            let _ = t.set_cli_connected(false).await;
        }
    }
    ui::success("Agent 聚合服务已停止");
    Ok(())
}

async fn handle_http_or_ws(
    mut stream: TcpStream,
    state: Arc<Mutex<AgentHubState>>,
    notify: Arc<Notify>,
    ws_tx: broadcast::Sender<String>,
    plugin_id: String,
    slot: Option<usize>,
    ttl_sec: u64,
) -> std::io::Result<()> {
    // Peek headers first to detect WebSocket upgrade cleanly
    let mut peek_buf = vec![0u8; 4096];
    let n = stream.peek(&mut peek_buf).await?;
    if n == 0 {
        return Ok(());
    }
    let peek_str = String::from_utf8_lossy(&peek_buf[..n]);
    let is_ws = peek_str
        .lines()
        .next()
        .map(|l| l.starts_with("GET /ws"))
        .unwrap_or(false)
        && peek_str.to_ascii_lowercase().contains("upgrade: websocket");

    if is_ws {
        if let Ok(mut ws) = tokio_tungstenite::accept_async(stream).await {
            // Send current snapshot immediately on connect
            let initial = {
                let mut st = state.lock().await;
                st.build_device_payload(&plugin_id, slot, ttl_sec, true)
            };
            let _ = ws.send(Message::Text(initial.to_string().into())).await;

            let mut rx = ws_tx.subscribe();
            loop {
                tokio::select! {
                    msg = rx.recv() => {
                        match msg {
                            Ok(txt) => {
                                if ws.send(Message::Text(txt.into())).await.is_err() {
                                    break;
                                }
                            }
                            Err(broadcast::error::RecvError::Lagged(_)) => continue,
                            Err(_) => break,
                        }
                    }
                    incoming = ws.next() => {
                        match incoming {
                            Some(Ok(Message::Close(_))) | None | Some(Err(_)) => break,
                            Some(Ok(Message::Ping(p))) => {
                                let _ = ws.send(Message::Pong(p)).await;
                            }
                            _ => {}
                        }
                    }
                }
            }
        }
        return Ok(());
    }

    // Standard lightweight HTTP/1.1 request reader
    let mut raw = Vec::with_capacity(2048);
    let mut tmp = [0u8; 2048];
    let mut header_end = None;
    let mut content_len = 0usize;

    loop {
        let r = stream.read(&mut tmp).await?;
        if r == 0 {
            break;
        }
        raw.extend_from_slice(&tmp[..r]);
        if header_end.is_none() {
            if let Some(pos) = find_subsequence(&raw, b"\r\n\r\n") {
                header_end = Some(pos + 4);
                let hdrs = String::from_utf8_lossy(&raw[..pos]);
                for line in hdrs.lines().skip(1) {
                    if let Some((k, v)) = line.split_once(':') {
                        if k.trim().eq_ignore_ascii_case("content-length") {
                            content_len = v.trim().parse().unwrap_or(0);
                        }
                    }
                }
            }
        }
        if let Some(hend) = header_end {
            if raw.len() >= hend + content_len || raw.len() > 512 * 1024 {
                break;
            }
        } else if raw.len() > 16 * 1024 {
            break;
        }
    }

    let Some(hend) = header_end else {
        return Ok(());
    };
    let head = String::from_utf8_lossy(&raw[..hend - 4]);
    let req_line = head.lines().next().unwrap_or("");
    let mut parts = req_line.split_whitespace();
    let method = parts.next().unwrap_or("");
    let target = parts.next().unwrap_or("/");
    let (path, query) = target.split_once('?').unwrap_or((target, ""));
    let body_slice = &raw[hend..raw.len().min(hend + content_len)];

    let (status_line, resp_json) = if method == "GET" && path == "/health" {
        ("200 OK", json!({ "ok": true }))
    } else if method == "GET" && path == "/status" {
        let mut st = state.lock().await;
        let payload = st.build_device_payload(&plugin_id, slot, ttl_sec, true);
        ("200 OK", payload)
    } else if method == "POST" && path == "/clear" {
        let clear_all = query.contains("all=1") || query.contains("all=true");
        let payload = {
            let mut st = state.lock().await;
            st.clear(clear_all);
            st.build_device_payload(&plugin_id, slot, ttl_sec, true)
        };
        let _ = ws_tx.send(payload.to_string());
        notify.notify_one();
        ("200 OK", json!({ "ok": true }))
    } else if method == "POST" && path.starts_with("/hook/") {
        let agent_slug = path.trim_start_matches("/hook/");
        if let Some(agent) = AgentKind::from_str_loose(agent_slug) {
            let event_hint = parse_query_param(query, "event").unwrap_or_default();
            let parsed: Value = serde_json::from_slice(body_slice).unwrap_or_else(|_| json!({}));
            let outcome = {
                let mut st = state.lock().await;
                match st.ingest_hook(agent, &event_hint, &parsed) {
                    IngestOutcome::Updated(s) => {
                        let p = st.build_device_payload(&plugin_id, slot, ttl_sec, true);
                        Ok((s, p))
                    }
                    IngestOutcome::Ignored(reason) => Err(reason),
                }
            };
            let ts = Local::now().format("%H:%M:%S");
            match outcome {
                Ok((summary, payload)) => {
                    println!(
                        "{} {} {}",
                        format!("[{ts}]").dimmed(),
                        "HOOK".green().bold(),
                        summary
                    );
                    let _ = ws_tx.send(payload.to_string());
                    notify.notify_one();
                }
                Err(reason) => {
                    println!(
                        "{} {} {}",
                        format!("[{ts}]").dimmed(),
                        "SKIP".dimmed(),
                        reason.dimmed()
                    );
                }
            }
            ("200 OK", json!({ "ok": true }))
        } else {
            (
                "400 Bad Request",
                json!({ "ok": false, "error": format!("unknown agent '{agent_slug}'") }),
            )
        }
    } else {
        ("404 Not Found", json!({ "ok": false, "error": "not found" }))
    };

    let body_bytes = resp_json.to_string();
    let resp = format!(
        "HTTP/1.1 {status_line}\r\n\
         Content-Type: application/json\r\n\
         Content-Length: {}\r\n\
         Connection: close\r\n\r\n\
         {body_bytes}",
        body_bytes.len()
    );
    stream.write_all(resp.as_bytes()).await?;
    stream.flush().await?;
    Ok(())
}

fn find_subsequence(haystack: &[u8], needle: &[u8]) -> Option<usize> {
    haystack.windows(needle.len()).position(|w| w == needle)
}

fn parse_query_param(query: &str, key: &str) -> Option<String> {
    for pair in query.split('&') {
        if let Some((k, v)) = pair.split_once('=') {
            if k == key {
                return Some(v.to_string());
            }
        }
    }
    None
}

// ============================================================================
// Unit Tests
// ============================================================================

#[cfg(test)]
mod tests {
    use super::*;
    use tempfile::tempdir;

    #[test]
    fn codex_init_preserves_existing_hooks_and_is_idempotent() {
        let dir = tempdir().unwrap();
        let path = dir.path().join("hooks.json");
        fs::write(
            &path,
            r#"{"hooks":{"Stop":[{"hooks":[{"type":"command","command":"echo custom"}]}]}}"#,
        )
        .unwrap();

        install_codex_hooks(&path, "/usr/local/bin/code-buddy", "127.0.0.1", 17890).unwrap();
        install_codex_hooks(&path, "/usr/local/bin/code-buddy", "127.0.0.1", 17890).unwrap();

        let val: Value = serde_json::from_str(&fs::read_to_string(&path).unwrap()).unwrap();
        let stop = val["hooks"]["Stop"].as_array().unwrap();
        // 1 custom + 1 code-buddy (deduplicated)
        assert_eq!(stop.len(), 2);
        assert!(val["hooks"]["PermissionRequest"].as_array().unwrap().len() == 1);

        let removed = remove_codex_hooks(&path).unwrap();
        assert!(removed >= 7);
        let after: Value = serde_json::from_str(&fs::read_to_string(&path).unwrap()).unwrap();
        assert_eq!(after["hooks"]["Stop"].as_array().unwrap().len(), 1);
    }

    #[test]
    fn agy_init_and_remove_keeps_other_named_hooks() {
        let dir = tempdir().unwrap();
        let path = dir.path().join("hooks.json");
        fs::write(&path, r#"{"my-lint":{"enabled":true}}"#).unwrap();

        install_agy_hooks(&path, "/usr/local/bin/code-buddy", "127.0.0.1", 17890).unwrap();
        let val: Value = serde_json::from_str(&fs::read_to_string(&path).unwrap()).unwrap();
        assert!(val.get("my-lint").is_some());
        assert!(val.get(AGY_HOOK_KEY).is_some());

        let removed = remove_agy_hooks(&path).unwrap();
        assert_eq!(removed, 1);
        let after: Value = serde_json::from_str(&fs::read_to_string(&path).unwrap()).unwrap();
        assert!(after.get("my-lint").is_some());
        assert!(after.get(AGY_HOOK_KEY).is_none());
    }

    #[test]
    fn zcode_init_uses_hooks_events_and_enables_flag() {
        let dir = tempdir().unwrap();
        let path = dir.path().join("config.json");
        fs::write(
            &path,
            r#"{"hooks":{"enabled":false,"events":{"Stop":[{"hooks":[{"type":"command","command":"echo custom"}]}]}}}"#,
        )
        .unwrap();

        install_zcode_hooks(&path, "/usr/local/bin/code-buddy", "127.0.0.1", 17890).unwrap();
        let val: Value = serde_json::from_str(&fs::read_to_string(&path).unwrap()).unwrap();
        assert_eq!(val["hooks"]["enabled"], true);
        assert_eq!(val["hooks"]["events"]["Stop"].as_array().unwrap().len(), 2);
        assert_eq!(val["hooks"]["events"]["PermissionRequest"].as_array().unwrap().len(), 1);
        assert!(val["hooks"].get("PreToolUse").is_none());

        let removed = remove_zcode_hooks(&path).unwrap();
        assert_eq!(removed, 7);
        let after: Value = serde_json::from_str(&fs::read_to_string(&path).unwrap()).unwrap();
        assert_eq!(after["hooks"]["events"]["Stop"].as_array().unwrap().len(), 1);
    }

    #[test]
    fn state_machine_maps_all_four_statuses_and_sorts_urgent_first() {
        let mut hub = AgentHubState::new(Duration::from_secs(180));
        hub.ingest_hook(
            AgentKind::Zcode,
            "UserPromptSubmit",
            &json!({"session_id":"z1","prompt":"重构网络模块"}),
        );
        hub.ingest_hook(
            AgentKind::Codex,
            "PermissionRequest",
            &json!({"session_id":"c1","prompt":"推送分支","tool_name":"exec_command","tool_input":{"command":"git push"}}),
        );
        hub.ingest_hook(
            AgentKind::Agy,
            "PreToolUse",
            &json!({"conversationId":"a1","lastUserInput":"设计原型","toolCall":{"name":"ask_question","args":{"questions":[{"question":"选择方案 A 还是 B?"}]}}}),
        );
        hub.ingest_hook(
            AgentKind::Agy,
            "Stop",
            &json!({"conversationId":"a2","lastUserInput":"跑单测","terminationReason":"ERROR","error":"network timeout"}),
        );

        let payload = hub.build_device_payload("desktop2_agent", None, 90, true);
        let items = payload["items"].as_array().unwrap();
        assert_eq!(items.len(), 4);
        assert_eq!(items[0]["status"], "approval");
        assert_eq!(items[1]["status"], "confirm");
        assert_eq!(items[2]["status"], "error");
        assert_eq!(items[3]["status"], "running");
        assert_eq!(items[0]["filled"], "1");
        assert_eq!(items[1]["filled"], "1");
        assert_eq!(items[2]["filled"], "1");
        assert_eq!(items[3]["filled"], "0");
        assert_eq!(items[0]["ticking"], true);
        assert_eq!(items[2]["ticking"], false);
        assert_eq!(payload["vars"]["agent.summary_urgent"], "1");

        hub.ingest_hook(
            AgentKind::Zcode,
            "Stop",
            &json!({"session_id":"z1"}),
        );
        let payload2 = hub.build_device_payload("desktop2_agent", None, 90, true);
        let items2 = payload2["items"].as_array().unwrap();
        let done_item = items2.iter().find(|it| it["status"] == "done").unwrap();
        assert_eq!(done_item["filled"], "1");
        assert_eq!(done_item["urgent"], "0");
        assert_eq!(done_item["ticking"], false);
    }

    #[test]
    fn auto_prunes_completed_tasks_when_exceeding_12() {
        let mut hub = AgentHubState::new(Duration::from_secs(180));
        for i in 0..10 {
            hub.ingest_hook(
                AgentKind::Codex,
                "UserPromptSubmit",
                &json!({"session_id": format!("r{i}"), "prompt": format!("活跃任务 {i}")}),
            );
        }
        for i in 0..3 {
            hub.ingest_hook(
                AgentKind::Zcode,
                "Stop",
                &json!({"session_id": format!("d{i}"), "prompt": format!("已完成任务 {i}")}),
            );
        }
        // Adding the 13th task triggers auto-pruning of completed tasks, leaving 10 active tasks.
        let payload = hub.build_device_payload("desktop2_agent", None, 90, true);
        let items = payload["items"].as_array().unwrap();
        assert_eq!(items.len(), 10);
        assert!(items.iter().all(|it| it["status"] != "done"));
    }

    #[test]
    fn filters_codex_app_generated_and_internal_helper_sessions() {
        let mut hub = AgentHubState::new(Duration::from_secs(180));

        // Real user conversation in Codex
        assert!(matches!(
            hub.ingest_hook(AgentKind::Codex, "SessionStart", &json!({"session_id": "u1", "cwd": "/repo/note4"})),
            IngestOutcome::Ignored(_)
        ));
        assert!(matches!(
            hub.ingest_hook(
                AgentKind::Codex,
                "UserPromptSubmit",
                &json!({"session_id": "u1", "prompt": "修复 BLE 扫描偶发失败"})
            ),
            IngestOutcome::Updated(_)
        ));
        assert!(matches!(
            hub.ingest_hook(AgentKind::Codex, "Stop", &json!({"session_id": "u1"})),
            IngestOutcome::Updated(_)
        ));

        // Codex Desktop post-turn app-generated suggested follow-up conversation
        assert!(matches!(
            hub.ingest_hook(AgentKind::Codex, "SessionStart", &json!({"session_id": "app-1", "cwd": "/repo/note4"})),
            IngestOutcome::Ignored(_)
        ));
        assert!(matches!(
            hub.ingest_hook(
                AgentKind::Codex,
                "UserPromptSubmit",
                &json!({"session_id": "app-1", "prompt": "This is an app-generated request for a suggested follow-up prompt based on the conversation."})
            ),
            IngestOutcome::Ignored(_)
        ));
        assert!(matches!(
            hub.ingest_hook(AgentKind::Codex, "PreToolUse", &json!({"session_id": "app-1", "tool_name": "read_file"})),
            IngestOutcome::Ignored(_)
        ));
        assert!(matches!(
            hub.ingest_hook(AgentKind::Codex, "Stop", &json!({"session_id": "app-1"})),
            IngestOutcome::Ignored(_)
        ));

        // Codex ephemeral title generator
        assert!(matches!(
            hub.ingest_hook(
                AgentKind::Codex,
                "UserPromptSubmit",
                &json!({"session_id": "title-1", "prompt": "Generate a concise, single-line task title for the following prompt"})
            ),
            IngestOutcome::Ignored(_)
        ));

        // Codex Desktop internal background thread with no prompt & no cwd (would fall back to "Codex 任务")
        assert!(matches!(
            hub.ingest_hook(AgentKind::Codex, "PostToolUse", &json!({"session_id": "bg-no-cwd", "tool_name": "exec"})),
            IngestOutcome::Ignored(_)
        ));
        assert!(matches!(
            hub.ingest_hook(AgentKind::Codex, "Stop", &json!({"session_id": "bg-no-cwd"})),
            IngestOutcome::Ignored(_)
        ));
        // Empty UserPromptSubmit or literal "Codex 任务" title is also ignored
        assert!(matches!(
            hub.ingest_hook(AgentKind::Codex, "UserPromptSubmit", &json!({"session_id": "bg-empty", "prompt": ""})),
            IngestOutcome::Ignored(_)
        ));
        assert!(matches!(
            hub.ingest_hook(AgentKind::Codex, "UserPromptSubmit", &json!({"session_id": "bg-lit", "prompt": "Codex 任务"})),
            IngestOutcome::Ignored(_)
        ));

        // Even if an app-generated prompt arrives on the SAME session_id as a real user task,
        // it must not overwrite or remove the user's real task.
        assert!(matches!(
            hub.ingest_hook(
                AgentKind::Codex,
                "UserPromptSubmit",
                &json!({"session_id": "u1", "prompt": "This is an app-generated request for a suggested title"})
            ),
            IngestOutcome::Ignored(_)
        ));

        let payload = hub.build_device_payload("desktop2_agent", None, 90, true);
        let items = payload["items"].as_array().unwrap();
        assert_eq!(items.len(), 1);
        assert_eq!(items[0]["title"], "修复 BLE 扫描偶发失败");
        assert_eq!(items[0]["status"], "done");
    }

    #[test]
    fn filters_zcode_and_agy_subagent_compaction_and_system_hooks() {
        let mut hub = AgentHubState::new(Duration::from_secs(180));

        // ZCode compaction SessionStart & subagent events
        assert!(matches!(
            hub.ingest_hook(AgentKind::Zcode, "SessionStart", &json!({"session_id": "z-cmp", "source": "compact"})),
            IngestOutcome::Ignored(_)
        ));
        assert!(matches!(
            hub.ingest_hook(AgentKind::Zcode, "PreToolUse", &json!({"session_id": "z-sub", "parent_session_id": "z-main", "tool_name": "grep"})),
            IngestOutcome::Ignored(_)
        ));
        assert!(matches!(
            hub.ingest_hook(AgentKind::Zcode, "UserPromptSubmit", &json!({"session_id": "z-warm", "prompt": "warmup"})),
            IngestOutcome::Ignored(_)
        ));

        // AGY subagent & system wakeup message
        assert!(matches!(
            hub.ingest_hook(AgentKind::Agy, "PreInvocation", &json!({"conversationId": "a-sub", "parentConversationId": "a-main", "lastUserInput": "Explore codebase"})),
            IngestOutcome::Ignored(_)
        ));
        assert!(matches!(
            hub.ingest_hook(AgentKind::Agy, "PreInvocation", &json!({"conversationId": "a-sys", "lastUserInput": "[Message] timestamp=2026-12-02 sender=task-1"})),
            IngestOutcome::Ignored(_)
        ));

        // Bare SessionStart without user prompt creates no card
        assert!(matches!(
            hub.ingest_hook(AgentKind::Agy, "SessionStart", &json!({"conversationId": "a-empty"})),
            IngestOutcome::Ignored(_)
        ));

        let payload = hub.build_device_payload("desktop2_agent", None, 90, true);
        assert_eq!(payload["items"].as_array().unwrap().len(), 0);
    }

    #[test]
    fn claude_init_preserves_settings_and_is_idempotent() {
        let dir = tempdir().unwrap();
        let path = dir.path().join("settings.json");
        fs::write(
            &path,
            r#"{"theme":"dark-ansi","env":{"FOO":"bar"},"hooks":{"Stop":[{"hooks":[{"type":"command","command":"echo custom"}]}]}}"#,
        )
        .unwrap();

        install_claude_hooks(&path, "/usr/local/bin/code-buddy", "127.0.0.1", 17890).unwrap();
        install_claude_hooks(&path, "/usr/local/bin/code-buddy", "127.0.0.1", 17890).unwrap();

        assert!(check_installed(AgentKind::Claude, &path));
        let val: Value = serde_json::from_str(&fs::read_to_string(&path).unwrap()).unwrap();
        assert_eq!(val["theme"], "dark-ansi");
        assert_eq!(val["env"]["FOO"], "bar");
        assert_eq!(val["hooks"]["Stop"].as_array().unwrap().len(), 2);
        assert_eq!(val["hooks"]["PermissionRequest"].as_array().unwrap().len(), 1);
        assert_eq!(val["hooks"]["Notification"].as_array().unwrap().len(), 1);
        assert_eq!(val["hooks"]["StopFailure"].as_array().unwrap().len(), 1);

        let removed = remove_claude_hooks(&path).unwrap();
        assert_eq!(removed, 10);
        assert!(!check_installed(AgentKind::Claude, &path));
        let after: Value = serde_json::from_str(&fs::read_to_string(&path).unwrap()).unwrap();
        assert_eq!(after["theme"], "dark-ansi");
        assert_eq!(after["hooks"]["Stop"].as_array().unwrap().len(), 1);
        assert!(after["hooks"].get("StopFailure").is_none());
    }

    #[test]
    fn dsh_init_writes_plugin_patches_cordis_and_removes_cleanly() {
        let dir = tempdir().unwrap();
        let dsh_home = dir.path().join(".dsh");
        fs::create_dir_all(&dsh_home).unwrap();
        let patch_path = dsh_home.join("cordis.patch.yml");
        fs::write(
            &patch_path,
            "- insert:\n    - id: rea-mcp\n      name: \"@deepseek-ai/dsh-mcp-client\"\n",
        )
        .unwrap();

        install_dsh_hooks(&dsh_home, "127.0.0.1", 17890).unwrap();
        install_dsh_hooks(&dsh_home, "127.0.0.1", 18080).unwrap();

        assert!(check_installed(AgentKind::Dsh, &patch_path));
        let plugin_path = dsh_plugin_path(&dsh_home);
        assert!(plugin_path.exists());
        let plugin_src = fs::read_to_string(&plugin_path).unwrap();
        assert!(plugin_src.contains("ctx.on('session/event'"));

        let patched = fs::read_to_string(&patch_path).unwrap();
        assert!(patched.contains("id: rea-mcp"));
        assert_eq!(patched.matches(DSH_PATCH_START).count(), 1);
        assert!(patched.contains("hubPort: 18080"));
        assert!(!patched.contains("hubPort: 17890"));

        let removed = remove_dsh_hooks(&dsh_home).unwrap();
        assert_eq!(removed, 2);
        assert!(!check_installed(AgentKind::Dsh, &patch_path));
        assert!(!plugin_path.exists());
        let restored = fs::read_to_string(&patch_path).unwrap();
        assert!(restored.contains("id: rea-mcp"));
        assert!(!restored.contains(DSH_PLUGIN_ID));
    }

    #[test]
    fn dsh_init_handles_empty_flow_array_patch_file() {
        let dir = tempdir().unwrap();
        let dsh_home = dir.path().join(".dsh");
        fs::create_dir_all(&dsh_home).unwrap();
        let patch_path = dsh_home.join("cordis.patch.yml");
        fs::write(&patch_path, "# user comment\n[]\n").unwrap();

        install_dsh_hooks(&dsh_home, "127.0.0.1", 17890).unwrap();
        let patched = fs::read_to_string(&patch_path).unwrap();
        assert!(patched.contains("# user comment"));
        assert!(!patched.lines().any(|l| l.trim() == "[]"));
        assert!(patched.contains("id: code-buddy-agent-monitor"));

        let removed = remove_dsh_hooks(&dsh_home).unwrap();
        assert_eq!(removed, 2);
    }

    #[test]
    fn claude_and_dsh_lifecycle_notifications_titles_and_subagent_filtering() {
        let mut hub = AgentHubState::new(Duration::from_secs(180));

        // 1. Claude main session + subagent event sharing the same session_id
        assert!(matches!(
            hub.ingest_hook(
                AgentKind::Claude,
                "UserPromptSubmit",
                &json!({"session_id": "cl-1", "cwd": "/repo/note4", "prompt": "实现 Claude Desktop 接入"})
            ),
            IngestOutcome::Updated(_)
        ));
        // Subagent hook with agent_id must be ignored without corrupting the main session
        assert!(matches!(
            hub.ingest_hook(
                AgentKind::Claude,
                "PostToolUseFailure",
                &json!({"session_id": "cl-1", "agent_id": "sub-99", "tool_name": "Bash", "error": "exit 1"})
            ),
            IngestOutcome::Ignored(_)
        ));
        // Idle notification is ignored; elicitation_dialog maps to Confirm; StopFailure maps to Error
        assert!(matches!(
            hub.ingest_hook(
                AgentKind::Claude,
                "Notification",
                &json!({"session_id": "cl-1", "notification_type": "idle_prompt", "message": "Idle"})
            ),
            IngestOutcome::Ignored(_)
        ));
        assert!(matches!(
            hub.ingest_hook(
                AgentKind::Claude,
                "Notification",
                &json!({"session_id": "cl-1", "notification_type": "elicitation_dialog", "message": "确认部署参数"})
            ),
            IngestOutcome::Updated(_)
        ));

        // 2. DSH session: user prompt -> title refinement -> approval/asked -> subagent ignored
        assert!(matches!(
            hub.ingest_hook(
                AgentKind::Dsh,
                "SessionTitle",
                &json!({"session_id": "dsh-orphan", "prompt": "未激活会话"})
            ),
            IngestOutcome::Ignored(_)
        ));
        assert!(matches!(
            hub.ingest_hook(
                AgentKind::Dsh,
                "UserPromptSubmit",
                &json!({"session_id": "dsh-1", "cwd": "/repo/note4", "prompt": "帮我检查 DeepSeek 桌面插件"})
            ),
            IngestOutcome::Updated(_)
        ));
        assert!(matches!(
            hub.ingest_hook(
                AgentKind::Dsh,
                "SessionTitle",
                &json!({"session_id": "dsh-1", "prompt": "检查 DeepSeek 桌面插件"})
            ),
            IngestOutcome::Updated(_)
        ));
        assert!(matches!(
            hub.ingest_hook(
                AgentKind::Dsh,
                "PermissionRequest",
                &json!({"session_id": "dsh-1", "tool_name": "bash", "reason": "git push origin main"})
            ),
            IngestOutcome::Updated(_)
        ));
        assert!(matches!(
            hub.ingest_hook(
                AgentKind::Dsh,
                "UserPromptSubmit",
                &json!({"session_id": "dsh-sub", "delegationDepth": 1, "prompt": "subagent work"})
            ),
            IngestOutcome::Ignored(_)
        ));

        let payload = hub.build_device_payload("desktop2_agent", None, 90, true);
        let items = payload["items"].as_array().unwrap();
        assert_eq!(items.len(), 2);
        assert_eq!(items[0]["agent"], "dsh");
        assert_eq!(items[0]["status"], "approval");
        assert_eq!(items[0]["title"], "检查 DeepSeek 桌面插件");
        assert!(items[0]["detail"].as_str().unwrap().contains("git push origin main"));

        assert_eq!(items[1]["agent"], "claude");
        assert_eq!(items[1]["status"], "confirm");
        assert_eq!(items[1]["title"], "实现 Claude Desktop 接入");

        let footer = payload["vars"]["agent.footer_left"].as_str().unwrap();
        assert!(footer.contains("Claude 1"));
        assert!(footer.contains("DSH 1"));

        // Claude StopFailure -> Error
        assert!(matches!(
            hub.ingest_hook(
                AgentKind::Claude,
                "StopFailure",
                &json!({"session_id": "cl-1", "error": "rate limit exceeded"})
            ),
            IngestOutcome::Updated(_)
        ));
        let payload2 = hub.build_device_payload("desktop2_agent", None, 90, true);
        let claude_item = payload2["items"]
            .as_array()
            .unwrap()
            .iter()
            .find(|it| it["agent"] == "claude")
            .unwrap();
        assert_eq!(claude_item["status"], "error");
        assert!(claude_item["detail"].as_str().unwrap().contains("rate limit exceeded"));
    }
}
