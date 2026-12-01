# Zectrix NOTE4 桌面插件开发指南（`.n4p`）

Zectrix NOTE4 自定义固件将所有桌面页面（Desktop 1 / 2 / 3 ...）彻底与基础骨架解耦：

- **基础框架永久保留**：顶部状态栏、负一屏（实时终端 / 系统监控）、设置菜单、时间同步（SNTP/RTC）、Wi-Fi 与离线重试框架。
- **所有桌面槽位插件化**：每个桌面独立打包为一个 `.n4p` 单文件（内部可包含多文件源码与自定义图标资源），通过未来 CLI 推送**新增**或**替换**；任意环节校验/渲染/写入失败自动回退，掉电中断重启自动恢复备份。

---

## 目录结构

每个插件既可以是**单文件**（仅一个 `manifest.json`），也可以是**多文件目录**（打包器自动合并成一个 `.n4p`）：

```text
plugins/
├── desktop1_weather/          # 官方默认桌面 1（天气看板）
│   └── manifest.json          # 或拆分为 manifest.json + layout.json + data_sources.json + assets/*.png
├── dist/
│   └── desktop1_weather.n4p   # 打包产物（单文件，可直接由 CLI 推送）
└── tools/
    └── pack_plugin.py         # 打包/校验工具
```

---

## 打包命令

```bash
# 1. 将插件目录打包为单个 .n4p 文件
python3 plugins/tools/pack_plugin.py plugins/desktop1_weather -o plugins/dist/desktop1_weather.n4p

# 2. （可选）同时生成出厂兜底 C 头文件（仅更新内置默认桌面 1 时需要）
python3 plugins/tools/pack_plugin.py plugins/desktop1_weather \
  -o plugins/dist/desktop1_weather.n4p \
  --c-header firmware/components/note4_plugins/default_desktop1_n4p.h

# 3. 校验已打包的 .n4p 文件（魔数、API 版本、CRC32、JSON 结构）
python3 plugins/tools/pack_plugin.py --verify plugins/dist/desktop1_weather.n4p
```

多文件项目支持在插件目录中拆分：
- `manifest.json`：元信息（`id`, `name`, `version`, `author`, `api_version`）
- `layout.json`（可选）：声明式 400×300 绘制节点列表（`ops`）
- `data_sources.json`（可选）：联网数据源定义（`data_sources`）
- `assets/*.png`（可选）：自定义黑白图标，打包器自动转换为 1bpp 位图内嵌进 `.n4p`，在布局中通过 `{"op":"bitmap","asset":"<name>",...}` 引用

---

## 支持的数据源类型（`data_sources`）

| `type` | 说明 | 自动暴露模板变量 |
|---|---|---|
| `open_meteo_weather` | 内置 Open-Meteo 天气 + AQI | `weather.temp`, `weather.humidity`, `weather.desc`, `weather.aqi`, `weather.aqi_level`, `weather.icon`, `forecast[0..2].*` |
| `online_quote` | 内置联网今日谨言（一言/古诗词） | `quote.text`, `quote.author` |
| `http_json` | 通用 REST/JSON 接口（可配 `url`、`headers`、`extract` 点分路径映射） | 自定义 `extract` 键名，例如 `{{btc.price}}`、`{{todo.count}}` |

此外框架自动注入系统变量：`time.hhmm`, `time.ampm`, `date.md`, `date.weekday`, `date.lunar`, `device.location`, `device.battery`, `device.wifi_ok` 等。

---

## 事务安全与失败回退机制

固件 `Note4PluginManager` 在 6MB `assets` SPIFFS 分区（`/storage/slot_<N>.n4p`）中管理所有桌面槽位（最多 8 个），每次 CLI 推送新增/替换均执行严格事务：

1. **前置校验**：校验 `.n4p` 头魔数 `N4P1`、插件 API 版本、整包 IEEE CRC32、JSON 合法性与资产表边界。
2. **离线沙盒预演**：在独立 400×300 临时画布上完整试渲染一次，确认不越界、无异常。
3. **两阶段落盘**：先写入 `/storage/slot_<N>.tmp` 并读回字节校验，再将旧文件原子重命名为 `slot_<N>.bak` 后切换新文件。
4. **热加载失败回退**：若写入、切换或重载失败，立即自动恢复 `slot_<N>.bak` 并删除 `.tmp`，保持原桌面完全不受影响。
5. **掉电自愈**：若在切换瞬间掉电，下次开机 `Init()` 自动清理残留 `.tmp` 并将 `.bak` 还原。
6. **兜底保障**：禁止删除最后一个桌面槽位；若整个存储分区损坏，自动回退到内置出厂 `desktop1_weather.n4p`。
