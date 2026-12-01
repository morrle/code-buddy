use std::fs;
use std::path::Path;

use serde::{Deserialize, Serialize};
use serde_json::Value;

use crate::error::{CliError, Result};

/// Binary constants matching `firmware/components/note4_plugins/include/note4_plugin_format.h`.
pub const N4P_MAGIC: &[u8; 4] = b"N4P1";
pub const N4P_FORMAT_VERSION: u16 = 1;
pub const N4P_RUNTIME_API_VERSION: u16 = 1;
pub const N4P_HEADER_SIZE: usize = 48;
pub const N4P_ASSET_ENTRY_SIZE: usize = 28;
pub const N4P_MAX_PACKAGE_BYTES: usize = 64 * 1024;
pub const MAX_DESKTOP_SLOTS: usize = 8;

/// Parsed & verified `.n4p` desktop plugin package.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct N4pPackage {
    pub format_version: u16,
    pub min_api_version: u16,
    pub plugin_id: String,
    pub name: String,
    pub version: String,
    pub author: Option<String>,
    pub payload_size: u32,
    pub payload_crc32: u32,
    pub package_size: usize,
    pub manifest_json_size: u32,
    pub assets: Vec<N4pAssetInfo>,
    #[serde(skip)]
    pub raw_bytes: Vec<u8>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct N4pAssetInfo {
    pub name: String,
    pub width: u16,
    pub height: u16,
    pub offset: u32,
    pub byte_len: u32,
}

/// Planned action for importing a desktop plugin onto the device.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum DesktopImportPlan {
    /// Replace an existing desktop slot (1-based `slot`, 0-based `slot - 1`).
    Replace { slot: usize },
    /// Append as the next contiguous desktop slot (1-based `slot`).
    Append { slot: usize },
}

impl DesktopImportPlan {
    pub fn slot_1based(&self) -> usize {
        match *self {
            DesktopImportPlan::Replace { slot } | DesktopImportPlan::Append { slot } => slot,
        }
    }

    pub fn slot_0based(&self) -> usize {
        self.slot_1based() - 1
    }

    pub fn is_replace(&self) -> bool {
        matches!(self, DesktopImportPlan::Replace { .. })
    }
}

/// Enforce the strict no-skip desktop slot rule:
/// - Desktops are 1-based (`1..=8`) and always contiguous (`1..=existing_count`).
/// - If `requested_slot` is `None`: append as `existing_count + 1` (if `< 8`).
/// - If `requested_slot` is `Some(s)`:
///   - `s == 0` -> error (Minus-One screen is permanent, desktop slots start at 1).
///   - `s > 8` -> error (exceeds `MAX_DESKTOP_SLOTS`).
///   - `1 <= s <= existing_count` -> `Replace { slot: s }`.
///   - `s == existing_count + 1` -> `Append { slot: s }` (contiguous append).
///   - `s > existing_count + 1` -> **ERROR `SlotSkipNotAllowed`** (e.g., if desktops 1 and 2 exist,
///     pushing to desktop 5 is strictly forbidden!).
pub fn plan_desktop_import(
    existing_count: usize,
    requested_slot: Option<usize>,
) -> Result<DesktopImportPlan> {
    match requested_slot {
        None => {
            if existing_count >= MAX_DESKTOP_SLOTS {
                return Err(CliError::SlotLimitReached {
                    existing_count,
                    max: MAX_DESKTOP_SLOTS,
                });
            }
            Ok(DesktopImportPlan::Append {
                slot: existing_count + 1,
            })
        }
        Some(0) => Err(CliError::InvalidSlotZero),
        Some(s) if s > MAX_DESKTOP_SLOTS => Err(CliError::SlotExceedsMax {
            requested: s,
            max: MAX_DESKTOP_SLOTS,
        }),
        Some(s) if s <= existing_count => Ok(DesktopImportPlan::Replace { slot: s }),
        Some(s) if s == existing_count + 1 => Ok(DesktopImportPlan::Append { slot: s }),
        Some(s) => Err(CliError::SlotSkipNotAllowed {
            requested: s,
            existing_count,
            next_slot: existing_count + 1,
        }),
    }
}

/// Parse and strictly validate a `.n4p` binary package before sending to firmware.
pub fn parse_and_validate(bytes: &[u8]) -> Result<N4pPackage> {
    if bytes.len() < N4P_HEADER_SIZE {
        return Err(CliError::InvalidN4p(format!(
            "文件过小（{} 字节，至少需要 {} 字节头信息）",
            bytes.len(),
            N4P_HEADER_SIZE
        )));
    }
    if bytes.len() > N4P_MAX_PACKAGE_BYTES {
        return Err(CliError::InvalidN4p(format!(
            "包体积超过上限（{} 字节，最大允许 {} 字节）",
            bytes.len(),
            N4P_MAX_PACKAGE_BYTES
        )));
    }

    if &bytes[0..4] != N4P_MAGIC {
        return Err(CliError::InvalidN4p(format!(
            "魔数不匹配，期望 'N4P1'，实际为 {:?}",
            &bytes[0..4]
        )));
    }

    let format_version = u16::from_le_bytes([bytes[4], bytes[5]]);
    let min_api_version = u16::from_le_bytes([bytes[6], bytes[7]]);
    let payload_size = u32::from_le_bytes([bytes[8], bytes[9], bytes[10], bytes[11]]);
    let payload_crc32 = u32::from_le_bytes([bytes[12], bytes[13], bytes[14], bytes[15]]);
    let plugin_id_raw = &bytes[16..40];
    let manifest_json_size = u32::from_le_bytes([bytes[40], bytes[41], bytes[42], bytes[43]]);
    let asset_count = u32::from_le_bytes([bytes[44], bytes[45], bytes[46], bytes[47]]);

    if format_version != N4P_FORMAT_VERSION {
        return Err(CliError::InvalidN4p(format!(
            "不支持的 .n4p 格式版本 {format_version}（当前支持 {N4P_FORMAT_VERSION}）"
        )));
    }
    if min_api_version > N4P_RUNTIME_API_VERSION {
        return Err(CliError::InvalidN4p(format!(
            "插件需要更高运行时 API 版本 {min_api_version}（固件支持 {N4P_RUNTIME_API_VERSION}）"
        )));
    }

    let expected_total = N4P_HEADER_SIZE + payload_size as usize;
    if bytes.len() != expected_total {
        return Err(CliError::InvalidN4p(format!(
            "包长度不一致：声明 {expected_total} 字节，实际 {} 字节",
            bytes.len()
        )));
    }

    let payload = &bytes[N4P_HEADER_SIZE..];
    let computed_crc = crc32fast::hash(payload);
    if computed_crc != payload_crc32 {
        return Err(CliError::InvalidN4p(format!(
            "IEEE CRC32 校验失败：期望 0x{payload_crc32:08X}，计算得 0x{computed_crc:08X}"
        )));
    }

    let plugin_id_end = plugin_id_raw
        .iter()
        .position(|&b| b == 0)
        .unwrap_or(plugin_id_raw.len());
    let plugin_id = std::str::from_utf8(&plugin_id_raw[..plugin_id_end])
        .map_err(|_| CliError::InvalidN4p("plugin_id 不是合法 UTF-8/ASCII".into()))?
        .to_string();
    if plugin_id.is_empty() {
        return Err(CliError::InvalidN4p("header 中 plugin_id 为空".into()));
    }

    let manifest_len = manifest_json_size as usize;
    let asset_table_bytes = (asset_count as usize)
        .checked_mul(N4P_ASSET_ENTRY_SIZE)
        .ok_or_else(|| CliError::InvalidN4p("asset_count 溢出".into()))?;
    let blobs_start = manifest_len
        .checked_add(asset_table_bytes)
        .ok_or_else(|| CliError::InvalidN4p("payload 布局溢出".into()))?;
    if blobs_start > payload.len() {
        return Err(CliError::InvalidN4p(
            "manifest 与资产表超出 payload 边界".into(),
        ));
    }

    let manifest_str = std::str::from_utf8(&payload[..manifest_len])
        .map_err(|e| CliError::InvalidN4p(format!("manifest 不是有效 UTF-8: {e}")))?;
    let manifest: Value = serde_json::from_str(manifest_str)
        .map_err(|e| CliError::InvalidN4p(format!("manifest JSON 解析失败: {e}")))?;

    let manifest_id = manifest
        .get("id")
        .and_then(|v| v.as_str())
        .ok_or_else(|| CliError::InvalidN4p("manifest.json 缺少字符串字段 'id'".into()))?;
    if manifest_id != plugin_id {
        return Err(CliError::InvalidN4p(format!(
            "header plugin_id ({plugin_id}) 与 manifest.id ({manifest_id}) 不一致"
        )));
    }

    let name = manifest
        .get("name")
        .and_then(|v| v.as_str())
        .ok_or_else(|| CliError::InvalidN4p("manifest.json 缺少字符串字段 'name'".into()))?
        .to_string();
    if manifest.get("layout").is_none() {
        return Err(CliError::InvalidN4p("manifest.json 缺少必需字段 'layout'".into()));
    }
    let version = manifest
        .get("version")
        .and_then(|v| v.as_str())
        .unwrap_or("0.1.0")
        .to_string();
    let author = manifest
        .get("author")
        .and_then(|v| v.as_str())
        .map(|s| s.to_string());

    let blobs_len = payload.len() - blobs_start;
    let mut assets = Vec::with_capacity(asset_count as usize);
    for i in 0..asset_count as usize {
        let base = manifest_len + i * N4P_ASSET_ENTRY_SIZE;
        let entry = &payload[base..base + N4P_ASSET_ENTRY_SIZE];
        let name_end = entry[0..16].iter().position(|&b| b == 0).unwrap_or(16);
        let asset_name = std::str::from_utf8(&entry[0..name_end])
            .map_err(|_| CliError::InvalidN4p(format!("资产 #{i} 名称不是合法 ASCII")))?
            .to_string();
        let width = u16::from_le_bytes([entry[16], entry[17]]);
        let height = u16::from_le_bytes([entry[18], entry[19]]);
        let offset = u32::from_le_bytes([entry[20], entry[21], entry[22], entry[23]]);
        let byte_len = u32::from_le_bytes([entry[24], entry[25], entry[26], entry[27]]);

        let end = (offset as usize)
            .checked_add(byte_len as usize)
            .ok_or_else(|| CliError::InvalidN4p(format!("资产 '{asset_name}' 偏移量溢出")))?;
        if end > blobs_len {
            return Err(CliError::InvalidN4p(format!(
                "资产 '{asset_name}' 超出位图数据边界 ({end} > {blobs_len})"
            )));
        }
        let expected_bitmap_bytes = ((width as usize + 7) / 8) * (height as usize);
        if byte_len as usize != expected_bitmap_bytes {
            return Err(CliError::InvalidN4p(format!(
                "资产 '{asset_name}' 位图大小不匹配 ({width}x{height} 应为 {expected_bitmap_bytes} 字节，实际 {byte_len})"
            )));
        }

        assets.push(N4pAssetInfo {
            name: asset_name,
            width,
            height,
            offset,
            byte_len,
        });
    }

    Ok(N4pPackage {
        format_version,
        min_api_version,
        plugin_id,
        name,
        version,
        author,
        payload_size,
        payload_crc32,
        package_size: bytes.len(),
        manifest_json_size,
        assets,
        raw_bytes: bytes.to_vec(),
    })
}

/// Load a desktop plugin from either a packed `.n4p` file or a source directory containing `manifest.json`.
pub fn load_package_from_path(path: &Path) -> Result<N4pPackage> {
    if !path.exists() {
        return Err(CliError::InvalidN4p(format!(
            "路径不存在: {}",
            path.display()
        )));
    }
    if path.is_dir() {
        let bytes = pack_directory_no_png(path)?;
        return parse_and_validate(&bytes);
    }
    let bytes = fs::read(path)?;
    parse_and_validate(&bytes)
}

/// Pack a plugin source directory (JSON manifest + optional layout.json / data_sources.json)
/// directly into `.n4p` binary format. If `assets/*.png` exist, prompts user to use `pack_plugin.py`
/// or pass the already-packed `.n4p`.
pub fn pack_directory_no_png(dir: &Path) -> Result<Vec<u8>> {
    let manifest_path = dir.join("manifest.json");
    if !manifest_path.exists() {
        return Err(CliError::InvalidN4p(format!(
            "目录 {} 缺少 manifest.json",
            dir.display()
        )));
    }

    let assets_dir = dir.join("assets");
    if assets_dir.is_dir() {
        let has_png = fs::read_dir(&assets_dir)?
            .filter_map(|e| e.ok())
            .any(|e| {
                e.path()
                    .extension()
                    .and_then(|s| s.to_str())
                    .map(|ext| ext.eq_ignore_ascii_case("png"))
                    .unwrap_or(false)
            });
        if has_png {
            return Err(CliError::InvalidN4p(
                "插件目录包含 assets/*.png 位图图标，请先使用 `python3 plugins/tools/pack_plugin.py` 打包为 .n4p 文件后再导入"
                    .into(),
            ));
        }
    }

    let manifest_text = fs::read_to_string(&manifest_path)?;
    let mut manifest: Value = serde_json::from_str(&manifest_text)
        .map_err(|e| CliError::InvalidN4p(format!("manifest.json 解析失败: {e}")))?;
    let obj = manifest
        .as_object_mut()
        .ok_or_else(|| CliError::InvalidN4p("manifest.json 顶层必须是 JSON 对象".into()))?;

    for (key, filename) in [("layout", "layout.json"), ("data_sources", "data_sources.json")] {
        let ext_path = dir.join(filename);
        if !obj.contains_key(key) && ext_path.exists() {
            let ext_val: Value = serde_json::from_str(&fs::read_to_string(&ext_path)?)
                .map_err(|e| CliError::InvalidN4p(format!("{filename} 解析失败: {e}")))?;
            obj.insert(key.to_string(), ext_val);
        }
    }

    let id = obj
        .get("id")
        .and_then(|v| v.as_str())
        .ok_or_else(|| CliError::InvalidN4p("manifest.json 缺少 'id'".into()))?
        .to_string();
    if id.is_empty() || id.len() >= 24 || !id.is_ascii() {
        return Err(CliError::InvalidN4p(
            "plugin id 必须是 1..=23 字节的 ASCII 字符串".into(),
        ));
    }
    let min_api = obj
        .get("api_version")
        .and_then(|v| v.as_u64())
        .unwrap_or(1) as u16;

    let manifest_bytes =
        serde_json::to_vec(&manifest).map_err(|e| CliError::InvalidN4p(e.to_string()))?;
    let payload_crc32 = crc32fast::hash(&manifest_bytes);

    let mut pkg = Vec::with_capacity(N4P_HEADER_SIZE + manifest_bytes.len());
    pkg.extend_from_slice(N4P_MAGIC);
    pkg.extend_from_slice(&N4P_FORMAT_VERSION.to_le_bytes());
    pkg.extend_from_slice(&min_api.to_le_bytes());
    pkg.extend_from_slice(&(manifest_bytes.len() as u32).to_le_bytes());
    pkg.extend_from_slice(&payload_crc32.to_le_bytes());

    let mut id_buf = [0u8; 24];
    id_buf[..id.len()].copy_from_slice(id.as_bytes());
    pkg.extend_from_slice(&id_buf);

    pkg.extend_from_slice(&(manifest_bytes.len() as u32).to_le_bytes());
    pkg.extend_from_slice(&0u32.to_le_bytes()); // asset_count = 0
    pkg.extend_from_slice(&manifest_bytes);

    Ok(pkg)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::path::PathBuf;

    #[test]
    fn no_skip_desktop_slot_rules() {
        // Device currently has Desktop 1 and Desktop 2 (existing_count = 2).
        assert_eq!(
            plan_desktop_import(2, None).unwrap(),
            DesktopImportPlan::Append { slot: 3 }
        );
        assert_eq!(
            plan_desktop_import(2, Some(1)).unwrap(),
            DesktopImportPlan::Replace { slot: 1 }
        );
        assert_eq!(
            plan_desktop_import(2, Some(2)).unwrap(),
            DesktopImportPlan::Replace { slot: 2 }
        );
        // Contiguous next slot (3) is valid append.
        assert_eq!(
            plan_desktop_import(2, Some(3)).unwrap(),
            DesktopImportPlan::Append { slot: 3 }
        );

        // Skipping to Desktop 4 or Desktop 5 MUST be rejected!
        assert!(matches!(
            plan_desktop_import(2, Some(4)),
            Err(CliError::SlotSkipNotAllowed {
                requested: 4,
                existing_count: 2,
                next_slot: 3
            })
        ));
        assert!(matches!(
            plan_desktop_import(2, Some(5)),
            Err(CliError::SlotSkipNotAllowed {
                requested: 5,
                existing_count: 2,
                next_slot: 3
            })
        ));

        // Slot 0 (Minus-One) MUST be rejected!
        assert!(matches!(
            plan_desktop_import(2, Some(0)),
            Err(CliError::InvalidSlotZero)
        ));

        // Slot > 8 MUST be rejected!
        assert!(matches!(
            plan_desktop_import(2, Some(9)),
            Err(CliError::SlotExceedsMax {
                requested: 9,
                max: 8
            })
        ));

        // When 8 desktops exist, appending without slot is rejected, replacing 8 is allowed.
        assert!(matches!(
            plan_desktop_import(8, None),
            Err(CliError::SlotLimitReached {
                existing_count: 8,
                max: 8
            })
        ));
        assert_eq!(
            plan_desktop_import(8, Some(8)).unwrap(),
            DesktopImportPlan::Replace { slot: 8 }
        );
    }

    #[test]
    fn parse_real_repo_desktop1_n4p() {
        let n4p_path = PathBuf::from(env!("CARGO_MANIFEST_DIR"))
            .join("../plugins/dist/desktop1_weather.n4p");
        if n4p_path.exists() {
            let pkg = load_package_from_path(&n4p_path).expect("real desktop1_weather.n4p should parse");
            assert_eq!(pkg.format_version, 1);
            assert!(!pkg.plugin_id.is_empty());
            assert!(!pkg.name.is_empty());
            assert!(pkg.package_size > N4P_HEADER_SIZE);
        }
    }

    #[test]
    fn pack_real_repo_desktop1_dir() {
        let dir = PathBuf::from(env!("CARGO_MANIFEST_DIR"))
            .join("../plugins/desktop1_weather");
        if dir.exists() {
            let pkg = load_package_from_path(&dir).expect("desktop1_weather dir should pack & validate");
            assert_eq!(pkg.format_version, 1);
            assert!(!pkg.plugin_id.is_empty());
        }
    }

    #[test]
    fn reject_corrupted_crc() {
        let dir = PathBuf::from(env!("CARGO_MANIFEST_DIR"))
            .join("../plugins/desktop1_weather");
        if dir.exists() {
            let mut raw = pack_directory_no_png(&dir).unwrap();
            let last = raw.len() - 1;
            raw[last] ^= 0xFF;
            let err = parse_and_validate(&raw).unwrap_err();
            assert!(matches!(err, CliError::InvalidN4p(_)));
        }
    }
}
