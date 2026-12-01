use std::time::Duration;

use colored::*;
use serde::{Deserialize, Serialize};
use serde_json::json;

use crate::cli::{GlobalArgs, LocationAction, LocationArgs};
use crate::commands::connect_active_transport;
use crate::error::{CliError, Result};
use crate::protocol::{validate_location_config, LocationSetRequest};
use crate::transport::DeviceTransport;
use crate::ui;

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ResolvedPlace {
    pub name: String,
    pub display_detail: String,
    pub latitude: f64,
    pub longitude: f64,
    pub source: String,
}

/// Built-in offline coordinates for common Chinese & global cities so `location set <城市>` works even offline.
const BUILTIN_PLACES: &[(&str, &str, f64, f64)] = &[
    ("广州越秀", "广东省广州市越秀区", 23.1291, 113.2644),
    ("广州", "广东省广州市", 23.1291, 113.2644),
    ("广州天河", "广东省广州市天河区", 23.1353, 113.3612),
    ("北京", "北京市", 39.9042, 116.4074),
    ("北京朝阳", "北京市朝阳区", 39.9219, 116.4435),
    ("北京海淀", "北京市海淀区", 39.9593, 116.2980),
    ("上海", "上海市", 31.2304, 121.4737),
    ("上海浦东", "上海市浦东新区", 31.2215, 121.5444),
    ("上海徐汇", "上海市徐汇区", 31.1885, 121.4365),
    ("深圳", "广东省深圳市", 22.5431, 114.0579),
    ("深圳南山", "广东省深圳市南山区", 22.5333, 113.9304),
    ("深圳福田", "广东省深圳市福田区", 22.5410, 114.0545),
    ("杭州", "浙江省杭州市", 30.2741, 120.1551),
    ("杭州西湖", "浙江省杭州市西湖区", 30.2590, 120.1303),
    ("成都", "四川省成都市", 30.5728, 104.0668),
    ("南京", "江苏省南京市", 32.0603, 118.7969),
    ("武汉", "湖北省武汉市", 30.5928, 114.3055),
    ("西安", "陕西省西安市", 34.3416, 108.9398),
    ("重庆", "重庆市", 29.5630, 106.5516),
    ("苏州", "江苏省苏州市", 31.2989, 120.5853),
    ("天津", "天津市", 39.3434, 117.3616),
    ("长沙", "湖南省长沙市", 28.2282, 112.9388),
    ("郑州", "河南省郑州市", 34.7466, 113.6254),
    ("厦门", "福建省厦门市", 24.4798, 118.0894),
    ("青岛", "山东省青岛市", 36.0671, 120.3826),
    ("宁波", "浙江省宁波市", 29.8683, 121.5440),
    ("合肥", "安徽省合肥市", 31.8206, 117.2272),
    ("福州", "福建省福州市", 26.0745, 119.2965),
    ("昆明", "云南省昆明市", 25.0389, 102.7183),
    ("香港", "中国香港", 22.3193, 114.1694),
    ("澳门", "中国澳门", 22.1987, 113.5439),
    ("台北", "中国台湾台北市", 25.0330, 121.5654),
    ("Tokyo", "Tokyo, Japan", 35.6762, 139.6503),
    ("Singapore", "Singapore", 1.3521, 103.8198),
    ("San Francisco", "California, USA", 37.7749, -122.4194),
    ("New York", "New York, USA", 40.7128, -74.0060),
    ("London", "United Kingdom", 51.5072, -0.1276),
];

pub fn lookup_builtin_places(query: &str) -> Vec<ResolvedPlace> {
    let q = query.trim().to_ascii_lowercase();
    if q.is_empty() {
        return Vec::new();
    }

    let mut exact = Vec::new();
    let mut partial = Vec::new();

    for &(name, detail, lat, lon) in BUILTIN_PLACES {
        let name_l = name.to_ascii_lowercase();
        let detail_l = detail.to_ascii_lowercase();
        let item = ResolvedPlace {
            name: name.to_string(),
            display_detail: detail.to_string(),
            latitude: lat,
            longitude: lon,
            source: "builtin".to_string(),
        };
        if name_l == q {
            exact.push(item);
        } else if name_l.contains(&q) || detail_l.contains(&q) || q.contains(&name_l) {
            partial.push(item);
        }
    }

    exact.extend(partial);
    exact
}

#[derive(Debug, Deserialize)]
struct OpenMeteoGeoResp {
    results: Option<Vec<OpenMeteoGeoItem>>,
}

#[derive(Debug, Deserialize)]
struct OpenMeteoGeoItem {
    name: String,
    latitude: f64,
    longitude: f64,
    country: Option<String>,
    admin1: Option<String>,
    admin2: Option<String>,
}

/// Query Open-Meteo Geocoding API (same provider used by the firmware's weather client).
pub async fn geocode_online(query: &str, limit: usize) -> Result<Vec<ResolvedPlace>> {
    let client = reqwest::Client::builder()
        .connect_timeout(Duration::from_secs(6))
        .timeout(Duration::from_secs(10))
        .build()
        .map_err(|e| CliError::Transport {
            transport: "geocoding",
            message: format!("创建地理编码客户端失败: {e}"),
        })?;

    let resp = client
        .get("https://geocoding-api.open-meteo.com/v1/search")
        .query(&[
            ("name", query.trim()),
            ("count", &limit.max(1).to_string()),
            ("language", "zh"),
            ("format", "json"),
        ])
        .send()
        .await
        .map_err(|e| CliError::Transport {
            transport: "geocoding",
            message: format!("调用 Open-Meteo 地理编码接口失败: {e}"),
        })?;

    let parsed: OpenMeteoGeoResp = resp
        .json()
        .await
        .map_err(|e| CliError::Protocol(format!("地理编码结果解析失败: {e}")))?;

    let mut out = Vec::new();
    for item in parsed.results.unwrap_or_default() {
        let mut parts = Vec::new();
        if let Some(c) = item.country {
            parts.push(c);
        }
        if let Some(a1) = item.admin1 {
            parts.push(a1);
        }
        if let Some(a2) = item.admin2 {
            parts.push(a2);
        }
        let detail = if parts.is_empty() {
            item.name.clone()
        } else {
            parts.join(" · ")
        };
        out.push(ResolvedPlace {
            name: item.name,
            display_detail: detail,
            latitude: item.latitude,
            longitude: item.longitude,
            source: "open-meteo".to_string(),
        });
    }
    Ok(out)
}

pub async fn resolve_address_coordinates(
    name: &str,
    lat: Option<f64>,
    lon: Option<f64>,
) -> Result<(String, f64, f64, String)> {
    match (lat, lon) {
        (Some(la), Some(lo)) => {
            validate_location_config(name, la, lo)?;
            Ok((name.trim().to_string(), la, lo, "manual".into()))
        }
        (Some(_), None) | (None, Some(_)) => Err(CliError::Config(
            "手动指定坐标时需同时提供 `--lat` 与 `--lon`，或两者均省略以自动解析城市坐标".into(),
        )),
        (None, None) => {
            let builtin = lookup_builtin_places(name);
            if let Some(best) = builtin.first() {
                if best.name.eq_ignore_ascii_case(name.trim()) || builtin.len() == 1 {
                    let chosen_name = name.trim().to_string();
                    validate_location_config(&chosen_name, best.latitude, best.longitude)?;
                    return Ok((chosen_name, best.latitude, best.longitude, "builtin".into()));
                }
            }

            // Try online Open-Meteo geocoding for arbitrary addresses/districts.
            if let Ok(online) = geocode_online(name, 3).await {
                if let Some(first) = online.first() {
                    let chosen_name = name.trim().to_string();
                    validate_location_config(&chosen_name, first.latitude, first.longitude)?;
                    return Ok((
                        chosen_name,
                        first.latitude,
                        first.longitude,
                        format!("open-meteo ({})", first.display_detail),
                    ));
                }
            }

            // Fall back to best partial builtin match if online geocoding was unavailable.
            if let Some(best) = builtin.first() {
                let chosen_name = name.trim().to_string();
                validate_location_config(&chosen_name, best.latitude, best.longitude)?;
                return Ok((chosen_name, best.latitude, best.longitude, "builtin".into()));
            }

            Err(CliError::Config(format!(
                "未能自动解析地点 `{name}` 的经纬度，请使用 `--lat <纬度> --lon <经度>` 手动指定坐标"
            )))
        }
    }
}

pub async fn run_location(args: LocationArgs, global: &GlobalArgs) -> Result<()> {
    match args.action {
        LocationAction::Search { query } => {
            let mut places = lookup_builtin_places(&query);
            if let Ok(online) = geocode_online(&query, 5).await {
                places.extend(online);
            }

            if global.json {
                println!(
                    "{}",
                    serde_json::to_string_pretty(&json!({ "query": query, "results": places }))
                        .unwrap()
                );
                return Ok(());
            }

            if places.is_empty() {
                println!("{} 未找到匹配 `{query}` 的城市或地点。", "!".yellow().bold());
                return Ok(());
            }

            ui::section(&format!("地点搜索结果: {query}"));
            println!(
                "  {:<16} {:<11} {:<12} {:<12} {}",
                "名称".bold(),
                "纬度".bold(),
                "经度".bold(),
                "来源".bold(),
                "地区说明".bold()
            );
            println!("  {}", "─".repeat(82).dimmed());
            for p in &places {
                println!(
                    "  {:<16} {:<11.4} {:<12.4} {:<12} {}",
                    p.name, p.latitude, p.longitude, p.source, p.display_detail
                );
            }
            Ok(())
        }
        other => {
            let (_profile, transport) = connect_active_transport(global).await?;
            run_location_with_transport(transport.as_ref(), other, global.json).await
        }
    }
}

pub async fn run_location_with_transport(
    transport: &dyn DeviceTransport,
    action: LocationAction,
    json_output: bool,
) -> Result<()> {
    match action {
        LocationAction::Get => {
            let loc = transport.get_location().await?;
            if json_output {
                println!("{}", serde_json::to_string_pretty(&loc).unwrap());
                return Ok(());
            }
            ui::section("当前天气地址配置");
            ui::kv("地点名称", loc.name.bold());
            ui::kv("纬度 (lat)", format!("{:.4}", loc.latitude));
            ui::kv("经度 (lon)", format!("{:.4}", loc.longitude));
            Ok(())
        }
        LocationAction::Set {
            name,
            lat,
            lon,
            no_sync,
        } => {
            let (resolved_name, resolved_lat, resolved_lon, source) =
                resolve_address_coordinates(&name, lat, lon).await?;

            if !json_output {
                println!(
                    "{} 正在通过 [{}] 更新天气地点: {} ({:.4}, {:.4}, 来源: {})...",
                    "●".cyan(),
                    transport.endpoint_label(),
                    resolved_name.bold(),
                    resolved_lat,
                    resolved_lon,
                    source
                );
            }

            let saved = transport
                .set_location(&LocationSetRequest {
                    name: resolved_name,
                    latitude: resolved_lat,
                    longitude: resolved_lon,
                    refresh_now: !no_sync,
                })
                .await?;

            if json_output {
                println!(
                    "{}",
                    serde_json::to_string_pretty(&json!({
                        "ok": true,
                        "coordinate_source": source,
                        "refresh_triggered": !no_sync,
                        "location": saved,
                    }))
                    .unwrap()
                );
                return Ok(());
            }

            println!("{} 天气地点已保存至设备 NVS！", "✓".green().bold());
            ui::kv("地点名称", saved.name.bold());
            ui::kv(
                "经纬度坐标",
                format!("{:.4}, {:.4}", saved.latitude, saved.longitude),
            );
            ui::kv(
                "天气刷新",
                if !no_sync {
                    "已触发立即刷新"
                } else {
                    "未立即刷新（--no-sync）"
                },
            );
            Ok(())
        }
        LocationAction::Search { .. } => unreachable!(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn builtin_city_lookup_works_offline() {
        let res = lookup_builtin_places("广州越秀");
        assert!(!res.is_empty());
        assert_eq!(res[0].name, "广州越秀");
        assert!((res[0].latitude - 23.1291).abs() < 0.001);
        assert!((res[0].longitude - 113.2644).abs() < 0.001);
    }

    #[tokio::test]
    async fn resolve_manual_and_builtin_coordinates() {
        let (name, lat, lon, src) =
            resolve_address_coordinates("深圳南山", Some(22.5333), Some(113.9304))
                .await
                .unwrap();
        assert_eq!(name, "深圳南山");
        assert_eq!(src, "manual");
        assert!((lat - 22.5333).abs() < 1e-6);
        assert!((lon - 113.9304).abs() < 1e-6);

        let (name2, lat2, lon2, src2) = resolve_address_coordinates("北京朝阳", None, None)
            .await
            .unwrap();
        assert_eq!(name2, "北京朝阳");
        assert_eq!(src2, "builtin");
        assert!((lat2 - 39.9219).abs() < 0.01);
        assert!((lon2 - 116.4435).abs() < 0.01);

        // Passing only --lat without --lon must fail cleanly.
        assert!(resolve_address_coordinates("上海", Some(31.23), None)
            .await
            .is_err());
    }
}
