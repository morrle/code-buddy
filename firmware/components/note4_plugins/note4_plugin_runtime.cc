#include "note4_plugin_runtime.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

#include "note4_data_types.h"
#include "note4_font.h"
#include "note4_lunar.h"
#include "weather_icons.h"

#ifndef NOTE4_PLUGIN_HOST_BUILD
#include "esp_log.h"
#include "esp_timer.h"
#include "note4_http.h"
#include "note4_quote_client.h"
#include "note4_weather_client.h"
#endif

namespace {

#ifndef NOTE4_PLUGIN_HOST_BUILD
constexpr char kTag[] = "note4_plugin";
#endif
constexpr int kMaxLayoutDepth = 8;

WeatherIconId WmoToIcon(int code) {
    if (code == 0 || code == 1) return WeatherIconId::kSunny;
    if (code == 2) return WeatherIconId::kPartlyCloudy;
    if (code == 3) return WeatherIconId::kCloudy;
    if (code == 45 || code == 48) return WeatherIconId::kFog;
    if (code == 65 || code == 66 || code == 67 || code == 82) {
        return WeatherIconId::kHeavyRain;
    }
    if ((code >= 51 && code <= 64) || code == 80 || code == 81) {
        return WeatherIconId::kLightRain;
    }
    if ((code >= 71 && code <= 77) || code == 85 || code == 86) {
        return WeatherIconId::kSnow;
    }
    if (code >= 95) return WeatherIconId::kThunderstorm;
    return WeatherIconId::kPartlyCloudy;
}

const char* WmoToLabelZh(int code) {
    if (code == 0) return "晴";
    if (code == 1) return "晴间多云";
    if (code == 2) return "多云";
    if (code == 3) return "阴";
    if (code == 45 || code == 48) return "雾霾";
    if (code >= 51 && code <= 57) return "细雨";
    if (code == 61 || code == 80) return "小雨";
    if (code == 63 || code == 81) return "中雨";
    if (code == 65 || code == 82) return "大雨";
    if (code == 66 || code == 67) return "冻雨";
    if (code == 71 || code == 85) return "小雪";
    if (code == 73 || code == 75 || code == 77 || code == 86) return "降雪";
    if (code >= 95) return "雷阵雨";
    return "多云";
}

const char* WmoToShortLabelZh(int code) {
    if (code == 0 || code == 1) return "晴";
    if (code == 2) return "多云";
    if (code == 3) return "阴";
    if (code == 45 || code == 48) return "雾霾";
    if (code == 65 || code == 66 || code == 67 || code == 82) return "大雨";
    if ((code >= 51 && code <= 64) || code == 80 || code == 81) return "小雨";
    if ((code >= 71 && code <= 77) || code == 85 || code == 86) return "小雪";
    if (code >= 95) return "雷雨";
    return "多云";
}

const char* AqiLevelZh(int aqi) {
    if (aqi <= 50) return "优";
    if (aqi <= 100) return "良";
    if (aqi <= 150) return "轻度";
    if (aqi <= 200) return "中度";
    return "重度";
}

int JsonInt(const cJSON* obj, const char* key, int fallback = 0) {
    const cJSON* item = cJSON_GetObjectItem(obj, key);
    return cJSON_IsNumber(item) ? item->valueint : fallback;
}

bool JsonBool(const cJSON* obj, const char* key, bool fallback = false) {
    const cJSON* item = cJSON_GetObjectItem(obj, key);
    if (cJSON_IsBool(item)) {
        return cJSON_IsTrue(item);
    }
    return fallback;
}

const char* JsonStr(const cJSON* obj, const char* key, const char* fallback = "") {
    const cJSON* item = cJSON_GetObjectItem(obj, key);
    return (cJSON_IsString(item) && item->valuestring != nullptr)
               ? item->valuestring
               : fallback;
}

bool IsTruthy(const std::string& v) {
    return !v.empty() && v != "0" && v != "false" && v != "False";
}

void SetError(std::string* out, const char* msg) {
    if (out != nullptr && msg != nullptr) {
        *out = msg;
    }
}

int64_t NowMonotonicUs() {
#ifdef NOTE4_PLUGIN_HOST_BUILD
    return 1000000LL;
#else
    return esp_timer_get_time();
#endif
}

std::string FormatElapsedCompact(uint64_t sec) {
    char buf[32] = {};
    const uint64_t h = sec / 3600ULL;
    const uint64_t m = (sec % 3600ULL) / 60ULL;
    const uint64_t s = sec % 60ULL;
    if (h > 0) {
        std::snprintf(buf, sizeof(buf), "%lluh%llum%llus",
                      static_cast<unsigned long long>(h),
                      static_cast<unsigned long long>(m),
                      static_cast<unsigned long long>(s));
    } else if (m > 0) {
        std::snprintf(buf, sizeof(buf), "%llum%llus",
                      static_cast<unsigned long long>(m),
                      static_cast<unsigned long long>(s));
    } else {
        std::snprintf(buf, sizeof(buf), "%llus",
                      static_cast<unsigned long long>(s));
    }
    return buf;
}

std::string TruncateUtf8ToWidth(const Note4Canvas& canvas,
                                const std::string& input,
                                const Note4BitmapFont& font,
                                int max_w, int spacing) {
    if (max_w <= 0 ||
        canvas.MeasureUtf8(input.c_str(), font, spacing) <= max_w) {
        return input;
    }
    const char* kEllipsis = "...";
    const int ell_w = canvas.MeasureUtf8(kEllipsis, font, spacing);
    const int budget = std::max(0, max_w - ell_w);

    size_t pos = 0;
    size_t last_fit = 0;
    int width = 0;
    while (pos < input.size()) {
        const unsigned char c0 = static_cast<unsigned char>(input[pos]);
        size_t len = 1;
        uint32_t cp = '?';
        if ((c0 & 0x80U) == 0) {
            cp = c0;
        } else if ((c0 & 0xE0U) == 0xC0U && pos + 1 < input.size()) {
            len = 2;
            cp = ((c0 & 0x1FU) << 6) |
                 (static_cast<unsigned char>(input[pos + 1]) & 0x3FU);
        } else if ((c0 & 0xF0U) == 0xE0U && pos + 2 < input.size()) {
            len = 3;
            cp = ((c0 & 0x0FU) << 12) |
                 ((static_cast<unsigned char>(input[pos + 1]) & 0x3FU) << 6) |
                 (static_cast<unsigned char>(input[pos + 2]) & 0x3FU);
        } else if ((c0 & 0xF8U) == 0xF0U && pos + 3 < input.size()) {
            len = 4;
            cp = ((c0 & 0x07U) << 18) |
                 ((static_cast<unsigned char>(input[pos + 1]) & 0x3FU) << 12) |
                 ((static_cast<unsigned char>(input[pos + 2]) & 0x3FU) << 6) |
                 (static_cast<unsigned char>(input[pos + 3]) & 0x3FU);
        }
        const int adv = canvas.MeasureCodepoint(cp, font) + spacing;
        if (width + adv > budget) {
            break;
        }
        width += adv;
        pos += len;
        last_fit = pos;
    }
    return input.substr(0, last_fit) + kEllipsis;
}

#ifndef NOTE4_PLUGIN_HOST_BUILD
const cJSON* ResolveJsonPath(const cJSON* root, const std::string& path) {
    const cJSON* cur = root;
    size_t pos = 0;
    while (cur != nullptr && pos < path.size()) {
        size_t dot = path.find('.', pos);
        std::string token =
            (dot == std::string::npos) ? path.substr(pos)
                                       : path.substr(pos, dot - pos);
        if (cJSON_IsArray(cur)) {
            char* end_ptr = nullptr;
            const long idx = std::strtol(token.c_str(), &end_ptr, 10);
            if (end_ptr == token.c_str() || *end_ptr != '\0' || idx < 0) {
                return nullptr;
            }
            cur = cJSON_GetArrayItem(cur, static_cast<int>(idx));
        } else if (cJSON_IsObject(cur)) {
            cur = cJSON_GetObjectItem(cur, token.c_str());
        } else {
            return nullptr;
        }
        if (dot == std::string::npos) break;
        pos = dot + 1;
    }
    return cur;
}
#endif

}  // namespace

Note4DesktopPlugin::~Note4DesktopPlugin() { Reset(); }

void Note4DesktopPlugin::Reset() {
    if (manifest_root_ != nullptr) {
        cJSON_Delete(manifest_root_);
        manifest_root_ = nullptr;
    }
    layout_array_ = nullptr;
    id_.clear();
    name_.clear();
    version_.clear();
    author_.clear();
    package_crc32_ = 0;
    package_size_ = 0;
    data_sources_.clear();
    assets_.clear();
    vars_.clear();
    pushed_vars_.clear();
    pushed_items_.clear();
    dismissed_done_ids_.clear();
    clear_done_gen_ = 0;
    page_size_ = 4;
    current_page_ = 0;
    pushed_at_us_ = 0;
    push_ttl_sec_ = 90;
    expired_rendered_ = false;
    last_weather_ = {};
    last_quote_ = {};
    last_quote_sync_us_ = 0;
}

esp_err_t Note4DesktopPlugin::LoadFromPackage(const uint8_t* pkg_data,
                                              size_t pkg_len,
                                              std::string* out_error) {
    if (pkg_data == nullptr || pkg_len < sizeof(note4_plugin::Header) ||
        pkg_len > note4_plugin::kMaxPackageBytes) {
        SetError(out_error, "invalid plugin package size");
        return ESP_ERR_INVALID_SIZE;
    }

    note4_plugin::Header hdr = {};
    std::memcpy(&hdr, pkg_data, sizeof(hdr));

    if (std::memcmp(hdr.magic, note4_plugin::kMagic, 4) != 0) {
        SetError(out_error, "invalid .n4p magic header");
        return ESP_ERR_INVALID_ARG;
    }
    if (hdr.format_version != note4_plugin::kFormatVersion) {
        SetError(out_error, "unsupported .n4p format version");
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (hdr.min_api_version > note4_plugin::kRuntimeApiVersion) {
        SetError(out_error, "plugin requires newer firmware API version");
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (hdr.payload_size != pkg_len - sizeof(hdr)) {
        SetError(out_error, "package payload length mismatch");
        return ESP_ERR_INVALID_SIZE;
    }

    const uint8_t* payload = pkg_data + sizeof(hdr);
    const uint32_t actual_crc =
        note4_plugin::ComputeCrc32(payload, hdr.payload_size);
    if (actual_crc != hdr.payload_crc32) {
        SetError(out_error, "package CRC32 checksum mismatch");
        return ESP_ERR_INVALID_CRC;
    }

    if (hdr.manifest_json_size == 0 ||
        hdr.manifest_json_size > hdr.payload_size) {
        SetError(out_error, "invalid manifest JSON bounds");
        return ESP_ERR_INVALID_SIZE;
    }

    const size_t asset_table_bytes =
        static_cast<size_t>(hdr.asset_count) * sizeof(note4_plugin::AssetEntry);
    if (hdr.asset_count > 32 ||
        hdr.manifest_json_size + asset_table_bytes > hdr.payload_size) {
        SetError(out_error, "invalid embedded asset table");
        return ESP_ERR_INVALID_SIZE;
    }

    std::string json_str(reinterpret_cast<const char*>(payload),
                         hdr.manifest_json_size);
    cJSON* root = cJSON_Parse(json_str.c_str());
    if (root == nullptr || !cJSON_IsObject(root)) {
        if (root != nullptr) cJSON_Delete(root);
        SetError(out_error, "manifest JSON parse failed");
        return ESP_ERR_INVALID_ARG;
    }

    const char* id = JsonStr(root, "id", "");
    const char* name = JsonStr(root, "name", "");
    const cJSON* layout = cJSON_GetObjectItem(root, "layout");
    if (id[0] == '\0' || name[0] == '\0' || !cJSON_IsArray(layout) ||
        cJSON_GetArraySize(layout) <= 0) {
        cJSON_Delete(root);
        SetError(out_error, "manifest missing required id/name/layout");
        return ESP_ERR_INVALID_ARG;
    }

    // Parse embedded custom 1bpp assets (if any)
    std::vector<BundledAsset> parsed_assets;
    const uint8_t* table_ptr = payload + hdr.manifest_json_size;
    const uint8_t* blob_base = table_ptr + asset_table_bytes;
    const size_t blob_avail =
        hdr.payload_size - hdr.manifest_json_size - asset_table_bytes;
    for (uint32_t i = 0; i < hdr.asset_count; ++i) {
        note4_plugin::AssetEntry ent = {};
        std::memcpy(&ent, table_ptr + i * sizeof(ent), sizeof(ent));
        if (ent.width == 0 || ent.height == 0 || ent.width > 256 ||
            ent.height > 256) {
            cJSON_Delete(root);
            SetError(out_error, "embedded asset dimensions out of bounds");
            return ESP_ERR_INVALID_SIZE;
        }
        const size_t min_bitmap_bytes =
            static_cast<size_t>((ent.width + 7U) / 8U) * ent.height;
        if (ent.byte_len < min_bitmap_bytes || ent.offset > blob_avail ||
            ent.byte_len > blob_avail - ent.offset) {
            cJSON_Delete(root);
            SetError(out_error, "embedded asset out of bounds");
            return ESP_ERR_INVALID_SIZE;
        }
        BundledAsset a;
        char name_buf[17] = {};
        std::memcpy(name_buf, ent.name, 16);
        a.name = name_buf;
        a.width = ent.width;
        a.height = ent.height;
        a.bitmap.assign(blob_base + ent.offset,
                        blob_base + ent.offset + ent.byte_len);
        parsed_assets.push_back(std::move(a));
    }

    // Parse data_sources
    std::vector<DataSourceDef> parsed_sources;
    const cJSON* ds_arr = cJSON_GetObjectItem(root, "data_sources");
    if (cJSON_IsArray(ds_arr)) {
        const int n = cJSON_GetArraySize(ds_arr);
        for (int i = 0; i < n; ++i) {
            const cJSON* item = cJSON_GetArrayItem(ds_arr, i);
            if (!cJSON_IsObject(item)) continue;
            DataSourceDef ds;
            ds.type = JsonStr(item, "type", "");
            ds.name = JsonStr(item, "name", name);
            ds.url = JsonStr(item, "url", "");
            const cJSON* ext = cJSON_GetObjectItem(item, "extract");
            if (cJSON_IsObject(ext)) {
                for (const cJSON* kv = ext->child; kv != nullptr; kv = kv->next) {
                    if (kv->string != nullptr && cJSON_IsString(kv) &&
                        kv->valuestring != nullptr) {
                        ds.extracts.push_back({kv->string, kv->valuestring});
                    }
                }
            }
            if (!ds.type.empty()) {
                parsed_sources.push_back(std::move(ds));
            }
        }
    }

    // Parse default variables
    std::map<std::string, std::string> parsed_vars;
    const cJSON* defs = cJSON_GetObjectItem(root, "defaults");
    if (cJSON_IsObject(defs)) {
        for (const cJSON* kv = defs->child; kv != nullptr; kv = kv->next) {
            if (kv->string == nullptr) continue;
            if (cJSON_IsString(kv) && kv->valuestring != nullptr) {
                parsed_vars[kv->string] = kv->valuestring;
            } else if (cJSON_IsNumber(kv)) {
                char buf[32] = {};
                std::snprintf(buf, sizeof(buf), "%g", kv->valuedouble);
                parsed_vars[kv->string] = buf;
            }
        }
    }

    // Commit parsed state under lock
    {
        std::lock_guard<std::mutex> lock(mutex_);
        Reset();
        manifest_root_ = root;
        layout_array_ = layout;
        id_ = id;
        name_ = name;
        version_ = JsonStr(root, "version", "1.0.0");
        author_ = JsonStr(root, "author", "");
        package_crc32_ = hdr.payload_crc32;
        package_size_ = pkg_len;
        assets_ = std::move(parsed_assets);
        data_sources_ = std::move(parsed_sources);
        vars_ = std::move(parsed_vars);

        // Sensible default host time so dry-run render always succeeds cleanly
        if (host_ctx_.local_tm.tm_year == 0) {
            host_ctx_.local_tm.tm_year = 2026 - 1900;
            host_ctx_.local_tm.tm_mon = 11;
            host_ctx_.local_tm.tm_mday = 1;
            host_ctx_.local_tm.tm_hour = 9;
            host_ctx_.local_tm.tm_min = 48;
            host_ctx_.local_tm.tm_wday = 2;
        }
    }

    // Sandbox dry-run render onto a heap-allocated scratch canvas (15 KB) to
    // verify layout safety without risking FreeRTOS task stack overflow!
    auto scratch = std::make_unique<Note4Canvas>();
    if (!scratch) {
        SetError(out_error, "out of memory for dry-run canvas");
        return ESP_ERR_NO_MEM;
    }
    scratch->Clear(true);
    Render(*scratch, {0, 28, Note4Canvas::kWidth, Note4Canvas::kHeight - 28});

    return ESP_OK;
}

void Note4DesktopPlugin::SetHostContext(const Note4PluginHostContext& ctx) {
    std::lock_guard<std::mutex> lock(mutex_);
    host_ctx_ = ctx;
}

namespace {

std::string ItemIdentityKey(const Note4PluginPushedItem& item) {
    auto id_it = item.fields.find("id");
    if (id_it != item.fields.end() && !id_it->second.empty()) {
        return id_it->second;
    }
    std::string key;
    auto a_it = item.fields.find("agent");
    if (a_it != item.fields.end()) key += a_it->second;
    key.push_back(':');
    auto t_it = item.fields.find("title");
    if (t_it != item.fields.end()) key += t_it->second;
    return key;
}

bool IsCompletedItem(const Note4PluginPushedItem& item) {
    auto it = item.fields.find("status");
    return it != item.fields.end() && it->second == "done";
}

}  // namespace

bool Note4DesktopPlugin::PruneCompletedItemsLocked(bool record_dismissed) {
    const size_t before = pushed_items_.size();
    auto it = std::remove_if(
        pushed_items_.begin(), pushed_items_.end(),
        [&](const Note4PluginPushedItem& item) {
            if (!IsCompletedItem(item)) return false;
            if (record_dismissed) {
                if (dismissed_done_ids_.size() >= 64) {
                    dismissed_done_ids_.clear();
                }
                dismissed_done_ids_.insert(ItemIdentityKey(item));
            }
            return true;
        });
    if (it == pushed_items_.end()) {
        return false;
    }
    pushed_items_.erase(it, pushed_items_.end());

    const size_t eff_ps = std::clamp<size_t>(page_size_, 1, 8);
    const size_t page_count =
        std::max<size_t>(1, (pushed_items_.size() + eff_ps - 1) / eff_ps);
    if (current_page_ >= page_count) {
        current_page_ = page_count - 1;
    }
    return pushed_items_.size() != before;
}

void Note4DesktopPlugin::RebuildAgentSummaryVarsLocked() {
    if (id_ != "desktop2_agent") {
        return;
    }
    const size_t total = pushed_items_.size();
    size_t urgent = 0;
    size_t running = 0;
    size_t c_codex = 0;
    size_t c_agy = 0;
    size_t c_zcode = 0;
    size_t c_claude = 0;
    size_t c_dsh = 0;

    for (const auto& item : pushed_items_) {
        auto st_it = item.fields.find("status");
        const std::string st = (st_it != item.fields.end()) ? st_it->second : "";
        if (st == "approval" || st == "confirm" || st == "error") {
            ++urgent;
        } else if (st == "running") {
            ++running;
        }
        auto ag_it = item.fields.find("agent");
        const std::string ag = (ag_it != item.fields.end()) ? ag_it->second : "";
        if (ag == "codex") ++c_codex;
        else if (ag == "agy") ++c_agy;
        else if (ag == "zcode") ++c_zcode;
        else if (ag == "claude") ++c_claude;
        else if (ag == "dsh") ++c_dsh;
    }

    if (urgent > 0) {
        pushed_vars_["agent.summary_pill"] = "! 需处理 " + std::to_string(urgent);
        pushed_vars_["agent.summary_urgent"] = "1";
        if (running > 0) {
            pushed_vars_["agent.summary_meta"] =
                "执行中 " + std::to_string(running) + " · 共 " +
                std::to_string(total) + " 任务";
        } else {
            pushed_vars_["agent.summary_meta"] =
                "共 " + std::to_string(total) + " 项任务";
        }
    } else if (running > 0) {
        pushed_vars_["agent.summary_pill"] = "执行中 " + std::to_string(running);
        pushed_vars_["agent.summary_urgent"] = "0";
        pushed_vars_["agent.summary_meta"] = "全部运行正常";
    } else if (total > 0) {
        pushed_vars_["agent.summary_pill"] = "已完成 " + std::to_string(total);
        pushed_vars_["agent.summary_urgent"] = "0";
        pushed_vars_["agent.summary_meta"] = "暂无待处理项";
    } else {
        pushed_vars_["agent.summary_pill"] = "空闲监听中";
        pushed_vars_["agent.summary_urgent"] = "0";
        pushed_vars_["agent.summary_meta"] = "等待 Agent 任务事件";
    }

    if (total == 0) {
        pushed_vars_["agent.footer_left"] = "Hooks 就绪 · 按需推送";
    } else {
        std::string fl;
        if (c_codex > 0) fl += "Codex " + std::to_string(c_codex);
        if (c_agy > 0) {
            if (!fl.empty()) fl += "  ";
            fl += "AGY " + std::to_string(c_agy);
        }
        if (c_zcode > 0) {
            if (!fl.empty()) fl += "  ";
            fl += "ZCode " + std::to_string(c_zcode);
        }
        if (c_claude > 0) {
            if (!fl.empty()) fl += "  ";
            fl += "Claude " + std::to_string(c_claude);
        }
        if (c_dsh > 0) {
            if (!fl.empty()) fl += "  ";
            fl += "DSH " + std::to_string(c_dsh);
        }
        pushed_vars_["agent.footer_left"] = fl.empty() ? "Agent 活跃中" : fl;
    }

    if (urgent > 0) {
        pushed_vars_["agent.footer_right"] =
            "请回桌面处理 " + std::to_string(urgent) + " 项";
    } else if (running > 0) {
        pushed_vars_["agent.footer_right"] = "自动监控中";
    } else {
        pushed_vars_["agent.footer_right"] = "全部就绪";
    }
}

void Note4DesktopPlugin::ApplyPushedData(
    const std::map<std::string, std::string>& vars,
    bool replace_vars,
    const std::vector<Note4PluginPushedItem>& items,
    bool has_items,
    size_t page_size,
    uint32_t ttl_sec,
    bool reset_page) {
    std::lock_guard<std::mutex> lock(mutex_);
    constexpr size_t kMaxPushedVars = 64;
    if (replace_vars) {
        pushed_vars_.clear();
        for (const auto& kv : vars) {
            if (pushed_vars_.size() >= kMaxPushedVars) break;
            pushed_vars_[kv.first] = kv.second;
        }
    } else {
        for (const auto& kv : vars) {
            if (pushed_vars_.find(kv.first) == pushed_vars_.end() &&
                pushed_vars_.size() >= kMaxPushedVars) {
                continue;
            }
            pushed_vars_[kv.first] = kv.second;
        }
    }
    bool mutated_items = false;
    if (has_items) {
        pushed_items_.clear();
        const size_t limit = std::min<size_t>(items.size(), 32);
        for (size_t i = 0; i < limit; ++i) {
            const Note4PluginPushedItem& item = items[i];
            const std::string key = ItemIdentityKey(item);
            if (IsCompletedItem(item)) {
                if (dismissed_done_ids_.count(key) > 0) {
                    mutated_items = true;
                    continue;
                }
            } else {
                // Task became active again; un-dismiss its ID.
                dismissed_done_ids_.erase(key);
            }
            pushed_items_.push_back(item);
        }
        // Automatically prune completed tasks when total count exceeds 12.
        if (pushed_items_.size() > 12) {
            if (PruneCompletedItemsLocked(true)) {
                mutated_items = true;
            }
        }
    }
    if (page_size > 0) {
        page_size_ = std::clamp<size_t>(page_size, 1, 8);
    }
    push_ttl_sec_ = ttl_sec;
    pushed_at_us_ = NowMonotonicUs();
    expired_rendered_ = false;

    if (mutated_items) {
        RebuildAgentSummaryVarsLocked();
    }

    const size_t page_count =
        std::max<size_t>(1, (pushed_items_.size() + page_size_ - 1) / page_size_);
    if (reset_page) {
        current_page_ = 0;
    } else if (current_page_ >= page_count) {
        current_page_ = page_count - 1;
    }
}

bool Note4DesktopPlugin::OnUpDownClick(int delta) {
    std::lock_guard<std::mutex> lock(mutex_);
    const size_t page_count =
        std::max<size_t>(1, (pushed_items_.size() + page_size_ - 1) / page_size_);
    if (page_count <= 1) {
        return false;
    }
    const int n = static_cast<int>(page_count);
    const int next = (static_cast<int>(current_page_) + delta % n + n) % n;
    current_page_ = static_cast<size_t>(next);
    return true;
}

bool Note4DesktopPlugin::OnOkDoubleClick() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!PruneCompletedItemsLocked(true)) {
        return false;
    }
    ++clear_done_gen_;
    RebuildAgentSummaryVarsLocked();
    return true;
}

uint32_t Note4DesktopPlugin::ClearDoneGeneration() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return clear_done_gen_;
}

bool Note4DesktopPlugin::NeedsPeriodicPartialRefresh(
    int64_t now_us, int64_t* out_interval_us) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (pushed_at_us_ <= 0) {
        return false;
    }
    const bool expired =
        (push_ttl_sec_ > 0) &&
        ((now_us - pushed_at_us_) >
         static_cast<int64_t>(push_ttl_sec_) * 1000000LL);
    if (expired) {
        if (!expired_rendered_) {
            if (out_interval_us != nullptr) {
                *out_interval_us = 0;
            }
            return true;
        }
        return false;
    }
    for (const auto& item : pushed_items_) {
        if (item.ticking) {
            if (out_interval_us != nullptr) {
                *out_interval_us = 15LL * 1000000LL;  // 15s local elapsed tick
            }
            return true;
        }
    }
    return false;
}

void Note4DesktopPlugin::ApplyWeatherSnapshotLocked(
    const Note4WeatherSnapshot& w) {
    vars_["weather.temp"] = std::to_string(w.current_temp);
    vars_["weather.humidity"] = std::to_string(w.current_humidity);
    vars_["weather.wmo"] = std::to_string(w.current_wmo_code);
    vars_["weather.label"] = WmoToLabelZh(w.current_wmo_code);
    vars_["weather.aqi"] = std::to_string(w.current_aqi);
    vars_["weather.aqi_level"] = AqiLevelZh(w.current_aqi);
    vars_["weather.aqi_valid"] = w.aqi_valid ? "1" : "0";

    for (size_t i = 0; i < 3; ++i) {
        const std::string p = "forecast." + std::to_string(i) + ".";
        vars_[p + "label"] = w.forecast[i].label;
        vars_[p + "date"] = w.forecast[i].date_str;
        vars_[p + "wmo"] = std::to_string(w.forecast[i].wmo_code);
        vars_[p + "short"] = WmoToShortLabelZh(w.forecast[i].wmo_code);
        vars_[p + "min"] = std::to_string(w.forecast[i].temp_min);
        vars_[p + "max"] = std::to_string(w.forecast[i].temp_max);
    }
}

void Note4DesktopPlugin::ApplyQuoteSnapshotLocked(const Note4QuoteSnapshot& q) {
    if (q.text[0] == '\0') {
        return;
    }
    vars_["quote.text"] = q.text;
    vars_["quote.author"] = q.author;
    if (q.author[0] != '\0') {
        vars_["quote.formatted"] =
            std::string("「") + q.text + "」 — " + q.author;
    } else {
        vars_["quote.formatted"] = std::string("「") + q.text + "」";
    }
}

void Note4DesktopPlugin::RestoreCachedData() {
#ifndef NOTE4_PLUGIN_HOST_BUILD
    std::lock_guard<std::mutex> lock(mutex_);
    for (const DataSourceDef& ds : data_sources_) {
        if (ds.type == "open_meteo_weather") {
            Note4WeatherSnapshot w;
            if (note4_weather::LoadCache(&w) == ESP_OK) {
                last_weather_ = w;
                ApplyWeatherSnapshotLocked(w);
            }
        } else if (ds.type == "online_quote") {
            Note4QuoteSnapshot q;
            if (note4_quote::LoadCache(&q) == ESP_OK) {
                last_quote_ = q;
                ApplyQuoteSnapshotLocked(q);
            }
        }
    }
#endif
}

bool Note4DesktopPlugin::ShouldSync(const Note4Config& config) const {
    if (data_sources_.empty()) {
        return false;
    }
    const size_t idx = slot_index_.load(std::memory_order_acquire);
    if (idx >= 32) {
        return false;
    }
    return (config.visible_pages_mask & (1U << idx)) != 0;
}

esp_err_t Note4DesktopPlugin::SyncGenericHttpJson(const DataSourceDef& ds,
                                                  const Note4Config& config,
                                                  int timeout_ms) {
#ifdef NOTE4_PLUGIN_HOST_BUILD
    (void)ds;
    (void)config;
    (void)timeout_ms;
    return ESP_OK;
#else
    if (ds.url.empty()) {
        return ESP_ERR_INVALID_ARG;
    }
    std::map<std::string, std::string> cfg_vars;
    char lat_s[24] = {}, lon_s[24] = {};
    std::snprintf(lat_s, sizeof(lat_s), "%.4f", config.latitude);
    std::snprintf(lon_s, sizeof(lon_s), "%.4f", config.longitude);
    cfg_vars["config.lat"] = lat_s;
    cfg_vars["config.lon"] = lon_s;
    cfg_vars["config.location"] = config.location_name;

    const std::string resolved_url = ExpandTemplate(ds.url, cfg_vars);

    std::string body;
    const esp_err_t err =
        note4_http::Get(resolved_url.c_str(), &body, timeout_ms, 16384);
    if (err != ESP_OK) {
        return err;
    }

    cJSON* root = cJSON_Parse(body.c_str());
    if (root == nullptr) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const HttpJsonExtract& ex : ds.extracts) {
            const cJSON* val = ResolveJsonPath(root, ex.json_path);
            if (val == nullptr) continue;
            if (cJSON_IsString(val) && val->valuestring != nullptr) {
                vars_[ex.var_key] = val->valuestring;
            } else if (cJSON_IsNumber(val)) {
                char num_buf[32] = {};
                std::snprintf(num_buf, sizeof(num_buf), "%.4g", val->valuedouble);
                vars_[ex.var_key] = num_buf;
            } else if (cJSON_IsBool(val)) {
                vars_[ex.var_key] = cJSON_IsTrue(val) ? "1" : "0";
            }
        }
    }
    cJSON_Delete(root);
    return ESP_OK;
#endif
}

esp_err_t Note4DesktopPlugin::Sync(const Note4Config& config, int timeout_ms) {
#ifdef NOTE4_PLUGIN_HOST_BUILD
    (void)config;
    (void)timeout_ms;
    return ESP_OK;
#else
    esp_err_t overall = ESP_OK;
    const int total_budget_ms = timeout_ms > 0 ? timeout_ms : 10000;
    const int64_t deadline_us =
        esp_timer_get_time() + static_cast<int64_t>(total_budget_ms) * 1000LL;
    for (const DataSourceDef& ds : data_sources_) {
        const int remaining_ms = static_cast<int>(
            (deadline_us - esp_timer_get_time()) / 1000LL);
        if (remaining_ms < 500 && ds.type != "online_quote") {
            ESP_LOGW(kTag, "plugin '%s' sync budget exhausted before '%s'",
                     id_.c_str(), ds.type.c_str());
            overall = ESP_ERR_TIMEOUT;
            break;
        }
        esp_err_t err = ESP_OK;
        if (ds.type == "open_meteo_weather") {
            if (!config.IsWeatherActivated()) {
                ESP_LOGI(kTag,
                         "skipping weather sync (not activated; configure via "
                         "'code-buddy weather set')");
                err = ESP_OK;
            } else {
                Note4WeatherSnapshot w;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    w = last_weather_;
                }
                err = note4_weather::FetchWeather(config, &w, remaining_ms);
                if (err == ESP_OK) {
                    note4_weather::SaveCache(w);
                    std::lock_guard<std::mutex> lock(mutex_);
                    last_weather_ = w;
                    ApplyWeatherSnapshotLocked(w);
                }
            }
        } else if (ds.type == "online_quote") {
            // Daily quote only needs to refresh once per local calendar day;
            // reuse RAM/NVS cache on subsequent weather syncs or same-day reboots.
            Note4QuoteSnapshot cached = {};
            int64_t last_sync_us = 0;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                cached = last_quote_;
                last_sync_us = last_quote_sync_us_;
            }
            if (!cached.valid && note4_quote::LoadCache(&cached) == ESP_OK) {
                std::lock_guard<std::mutex> lock(mutex_);
                last_quote_ = cached;
                ApplyQuoteSnapshotLocked(cached);
            }

            constexpr int64_t kFallbackQuoteTtlUs = 24LL * 3600LL * 1000000LL;
            const int64_t now_us = esp_timer_get_time();
            const bool cache_fresh =
                note4_quote::IsCacheFreshForToday(cached) ||
                (!note4_quote::IsSystemTimeValid() && cached.valid &&
                 last_sync_us > 0 &&
                 (now_us - last_sync_us) < kFallbackQuoteTtlUs);

            if (cache_fresh) {
                ESP_LOGI(kTag,
                         "online_quote cache hit for today (skipping network fetch)");
            } else {
                // Give online_quote its own independent budget so Cloudflare TLS on
                // ESP32-S3 is never starved by prior weather requests.
                Note4QuoteSnapshot q;
                const int quote_budget = std::max(remaining_ms, 6000);
                if (note4_quote::FetchOnlineQuote(&q, quote_budget) == ESP_OK) {
                    note4_quote::SaveCache(q);
                    std::lock_guard<std::mutex> lock(mutex_);
                    last_quote_ = q;
                    last_quote_sync_us_ = esp_timer_get_time();
                    ApplyQuoteSnapshotLocked(q);
                } else {
                    // Quote is non-critical decoration; keep cached/default quote
                    // without failing weather sync or re-triggering QWeather retries.
                    ESP_LOGW(kTag,
                             "online_quote sync failed (keeping cached quote)");
                }
            }
            err = ESP_OK;
        } else if (ds.type == "http_json") {
            err = SyncGenericHttpJson(ds, config, remaining_ms);
        } else {
            ESP_LOGW(kTag, "unknown data source type '%s' in plugin '%s'",
                     ds.type.c_str(), id_.c_str());
        }
        if (err != ESP_OK) {
            overall = err;
        }
    }
    return overall;
#endif
}

void Note4DesktopPlugin::BuildLiveVarsLocked(
    std::map<std::string, std::string>* out) const {
    *out = vars_;
    for (const auto& kv : pushed_vars_) {
        (*out)[kv.first] = kv.second;
    }

    const int64_t now_us = NowMonotonicUs();
    const bool has_push = (pushed_at_us_ > 0);
    const bool expired =
        !has_push ||
        (push_ttl_sec_ > 0 &&
         (now_us - pushed_at_us_) >
             static_cast<int64_t>(push_ttl_sec_) * 1000000LL);
    if (has_push && expired) {
        expired_rendered_ = true;
    }
    const bool hub_online = has_push && !expired;
    (*out)["hub.online"] = hub_online ? "1" : "0";
    if (!hub_online) {
        (*out)["agent.hub_online"] = "0";
    }

    const size_t eff_page_size = std::clamp<size_t>(page_size_, 1, 8);
    const size_t total_items = hub_online ? pushed_items_.size() : 0;
    const size_t page_count =
        std::max<size_t>(1, (total_items + eff_page_size - 1) / eff_page_size);
    const size_t eff_page = std::min(current_page_, page_count - 1);

    (*out)["items.count"] = std::to_string(total_items);
    (*out)["items.has_any"] = (total_items > 0) ? "1" : "0";
    (*out)["page.index"] = std::to_string(eff_page + 1);
    (*out)["page.count"] = std::to_string(page_count);
    (*out)["page.label"] =
        std::to_string(eff_page + 1) + "/" + std::to_string(page_count);
    (*out)["page.multi"] = (page_count > 1) ? "1" : "0";

    const uint64_t delta_sec =
        (hub_online && now_us > pushed_at_us_)
            ? static_cast<uint64_t>((now_us - pushed_at_us_) / 1000000LL)
            : 0ULL;

    for (size_t i = 0; i < eff_page_size; ++i) {
        const std::string prefix = "item." + std::to_string(i) + ".";
        const size_t idx = eff_page * eff_page_size + i;
        if (hub_online && idx < pushed_items_.size()) {
            const Note4PluginPushedItem& item = pushed_items_[idx];
            (*out)[prefix + "present"] = "1";
            for (const auto& kv : item.fields) {
                (*out)[prefix + kv.first] = kv.second;
            }
            if (id_ == "desktop2_agent") {
                auto st_it = item.fields.find("status");
                if (st_it != item.fields.end()) {
                    if (st_it->second == "approval" ||
                        st_it->second == "confirm" ||
                        st_it->second == "error" ||
                        st_it->second == "done") {
                        (*out)[prefix + "filled"] = "1";
                    } else if (st_it->second == "running") {
                        (*out)[prefix + "filled"] = "0";
                    }
                }
            }
            if (item.has_elapsed) {
                const uint64_t eff_sec =
                    static_cast<uint64_t>(item.elapsed_sec) +
                    (item.ticking ? delta_sec : 0ULL);
                (*out)[prefix + "elapsed"] = FormatElapsedCompact(eff_sec);
            }
        } else {
            (*out)[prefix + "present"] = "0";
        }
    }

    int disp_hour = host_ctx_.local_tm.tm_hour;
    const bool is_12h = !host_ctx_.config.use_24h;
    const char* ampm = (disp_hour >= 12) ? "下午" : "上午";
    if (is_12h) {
        disp_hour = disp_hour % 12;
        if (disp_hour == 0) disp_hour = 12;
    }

    char hhmm[12] = {};
    std::snprintf(hhmm, sizeof(hhmm), "%02d:%02d",
                  disp_hour, host_ctx_.local_tm.tm_min);
    (*out)["time.hhmm"] = hhmm;
    (*out)["time.is_12h"] = is_12h ? "1" : "0";
    (*out)["time.ampm"] = ampm;

    const int year = host_ctx_.local_tm.tm_year + 1900;
    const int month = host_ctx_.local_tm.tm_mon + 1;
    const int day = host_ctx_.local_tm.tm_mday;
    (*out)["time.year"] = std::to_string(year);
    (*out)["time.month"] = std::to_string(month);
    (*out)["time.day"] = std::to_string(day);
    (*out)["time.weekday"] = Note4WeekdayShortZh(host_ctx_.local_tm.tm_wday);

    const Note4LunarDate lunar = Note4SolarToLunar(year, month, day);
    char lunar_full[32] = {}, lunar_short[32] = {};
    Note4FormatLunar(lunar, lunar_full, sizeof(lunar_full), true);
    Note4FormatLunar(lunar, lunar_short, sizeof(lunar_short), false);
    (*out)["time.lunar"] = lunar_full;
    (*out)["time.lunar_short"] = lunar_short;

    (*out)["config.location"] =
        host_ctx_.config.location_name[0] != '\0'
            ? host_ctx_.config.location_name
            : Note4Config::kDefaultLocationName;
    (*out)["config.show_lunar"] = host_ctx_.config.show_lunar ? "1" : "0";

    const uint8_t bat_pct = host_ctx_.power.charge.full
                                ? 100U
                                : host_ctx_.power.battery_percent;
    (*out)["battery.percent"] = std::to_string(bat_pct);
    (*out)["battery.mv"] = std::to_string(host_ctx_.power.battery_mv);
}

std::string Note4DesktopPlugin::ExpandTemplate(
    std::string_view tmpl, const std::map<std::string, std::string>& vars) const {
    if (tmpl.empty()) return {};
    constexpr size_t kMaxExpandedBytes = 2048;
    std::string out;
    out.reserve(std::min<size_t>(tmpl.size() + 16, kMaxExpandedBytes));

    size_t pos = 0;
    while (pos < tmpl.size() && out.size() < kMaxExpandedBytes) {
        const size_t open = tmpl.find("{{", pos);
        if (open == std::string_view::npos) {
            out.append(tmpl.substr(pos, std::min(tmpl.size() - pos,
                                                 kMaxExpandedBytes - out.size())));
            break;
        }
        out.append(tmpl.substr(pos, std::min(open - pos,
                                             kMaxExpandedBytes - out.size())));
        const size_t close = tmpl.find("}}", open + 2);
        if (close == std::string_view::npos) {
            out.append(tmpl.substr(open, std::min(tmpl.size() - open,
                                                  kMaxExpandedBytes - out.size())));
            break;
        }
        const std::string key(tmpl.substr(open + 2, close - (open + 2)));
        auto it = vars.find(key);
        if (it != vars.end() && out.size() < kMaxExpandedBytes) {
            const size_t avail = kMaxExpandedBytes - out.size();
            out.append(it->second.data(), std::min(it->second.size(), avail));
        }
        pos = close + 2;
    }
    return out;
}

const Note4BitmapFont& Note4DesktopPlugin::ResolveFont(
    const char* font_name) const {
    if (font_name == nullptr) return Note4FontZh12();
    if (std::strcmp(font_name, "clock62") == 0) return Note4FontClock62();
    if (std::strcmp(font_name, "temp42") == 0) return Note4FontTemp42();
    if (std::strcmp(font_name, "num15") == 0) return Note4FontNum15();
    if (std::strcmp(font_name, "zh14") == 0) return Note4FontZh14();
    return Note4FontZh12();
}

const Note4DesktopPlugin::BundledAsset* Note4DesktopPlugin::FindAsset(
    const char* name) const {
    if (name == nullptr) return nullptr;
    for (const BundledAsset& a : assets_) {
        if (a.name == name) return &a;
    }
    return nullptr;
}

void Note4DesktopPlugin::Render(Note4Canvas& canvas, const Note4Rect& rect) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (layout_array_ == nullptr) {
        return;
    }
    std::map<std::string, std::string> live_vars;
    BuildLiveVarsLocked(&live_vars);
    ExecuteLayoutArray(canvas, rect, layout_array_, live_vars, 0);
}

void Note4DesktopPlugin::ExecuteLayoutArray(
    Note4Canvas& canvas, const Note4Rect& rect, const cJSON* array,
    const std::map<std::string, std::string>& vars, int depth) const {
    if (!cJSON_IsArray(array) || depth > kMaxLayoutDepth) return;
    const int n = cJSON_GetArraySize(array);
    for (int i = 0; i < n; ++i) {
        const cJSON* node = cJSON_GetArrayItem(array, i);
        if (cJSON_IsObject(node)) {
            ExecuteDrawOp(canvas, rect, node, vars, depth);
        }
    }
}

void Note4DesktopPlugin::ExecuteDrawOp(
    Note4Canvas& canvas, const Note4Rect& rect, const cJSON* node,
    const std::map<std::string, std::string>& vars, int depth) const {
    const char* op = JsonStr(node, "op", "");
    const int ox = rect.x;
    const int oy = rect.y;
    const bool black = JsonBool(node, "black", true);

    if (std::strcmp(op, "hline") == 0) {
        canvas.HLine(ox + JsonInt(node, "x"), oy + JsonInt(node, "y"),
                     JsonInt(node, "w"), black);
    } else if (std::strcmp(op, "vline") == 0) {
        canvas.VLine(ox + JsonInt(node, "x"), oy + JsonInt(node, "y"),
                     JsonInt(node, "h"), black);
    } else if (std::strcmp(op, "dashed_hline") == 0) {
        canvas.DashedHLine(ox + JsonInt(node, "x"), oy + JsonInt(node, "y"),
                           JsonInt(node, "w"), JsonInt(node, "dash", 2),
                           JsonInt(node, "gap", 2), black);
    } else if (std::strcmp(op, "dashed_vline") == 0) {
        canvas.DashedVLine(ox + JsonInt(node, "x"), oy + JsonInt(node, "y"),
                           JsonInt(node, "h"), JsonInt(node, "dash", 2),
                           JsonInt(node, "gap", 2), black);
    } else if (std::strcmp(op, "rect") == 0) {
        canvas.Rect(ox + JsonInt(node, "x"), oy + JsonInt(node, "y"),
                    JsonInt(node, "w"), JsonInt(node, "h"), black);
    } else if (std::strcmp(op, "fill_rect") == 0) {
        canvas.FillRect(ox + JsonInt(node, "x"), oy + JsonInt(node, "y"),
                        JsonInt(node, "w"), JsonInt(node, "h"), black);
    } else if (std::strcmp(op, "round_rect") == 0) {
        canvas.RoundRect(ox + JsonInt(node, "x"), oy + JsonInt(node, "y"),
                         JsonInt(node, "w"), JsonInt(node, "h"),
                         JsonInt(node, "r", 3), black);
    } else if (std::strcmp(op, "fill_round_rect") == 0) {
        canvas.FillRoundRect(ox + JsonInt(node, "x"), oy + JsonInt(node, "y"),
                             JsonInt(node, "w"), JsonInt(node, "h"),
                             JsonInt(node, "r", 3), black);
    } else if (std::strcmp(op, "text") == 0) {
        const char* font_name = JsonStr(node, "font", "zh12");
        const char* fb_font_name = JsonStr(node, "fallback_font", "");
        const char* align = JsonStr(node, "align", "left");
        const int spacing = JsonInt(node, "spacing", 0);
        const int max_w = JsonInt(node, "max_w", 0);
        const int x = ox + JsonInt(node, "x");
        int y = oy + JsonInt(node, "y");

        std::string txt = ExpandTemplate(JsonStr(node, "text", ""), vars);
        const Note4BitmapFont* font = &ResolveFont(font_name);

        if (max_w > 0 && canvas.MeasureUtf8(txt.c_str(), *font, spacing) > max_w) {
            const char* fb_text = JsonStr(node, "fallback_text", "");
            if (fb_text[0] != '\0') {
                txt = ExpandTemplate(fb_text, vars);
            }
            if (fb_font_name[0] != '\0' &&
                canvas.MeasureUtf8(txt.c_str(), *font, spacing) > max_w) {
                const int old_h = font->line_height;
                font = &ResolveFont(fb_font_name);
                y += (old_h - font->line_height) / 2;
            }
            if (JsonBool(node, "truncate", false) &&
                canvas.MeasureUtf8(txt.c_str(), *font, spacing) > max_w) {
                txt = TruncateUtf8ToWidth(canvas, txt, *font, max_w, spacing);
            }
        }

        if (std::strcmp(align, "right") == 0) {
            canvas.TextUtf8Right(x, y, txt.c_str(), *font, black, spacing);
        } else if (std::strcmp(align, "center") == 0) {
            canvas.TextUtf8Centered(x, y, txt.c_str(), *font, black, spacing);
        } else {
            canvas.TextUtf8(x, y, txt.c_str(), *font, black, spacing);
        }
    } else if (std::strcmp(op, "pill") == 0) {
        const Note4BitmapFont& font = ResolveFont(JsonStr(node, "font", "zh12"));
        const std::string txt = ExpandTemplate(JsonStr(node, "text", ""), vars);
        bool filled = JsonBool(node, "filled", true);
        const char* filled_var = JsonStr(node, "filled_var", "");
        if (filled_var[0] != '\0') {
            auto f_it = vars.find(filled_var);
            filled = (f_it != vars.end()) && IsTruthy(f_it->second);
        }

        const BundledAsset* icon = nullptr;
        std::string icon_name = JsonStr(node, "icon", "");
        const char* icon_var = JsonStr(node, "icon_var", "");
        if (icon_var[0] != '\0') {
            auto i_it = vars.find(icon_var);
            if (i_it != vars.end() && !i_it->second.empty()) {
                icon_name = std::string(JsonStr(node, "icon_prefix", "")) +
                            i_it->second;
            }
        }
        if (!icon_name.empty()) {
            icon = FindAsset(icon_name.c_str());
        }

        const int pad_x = (icon != nullptr) ? 5 : 4;
        const int icon_w = (icon != nullptr) ? icon->width : 0;
        const int icon_gap = (icon != nullptr && !txt.empty()) ? 3 : 0;
        const int text_w = canvas.MeasureUtf8(txt.c_str(), font);
        const int w = pad_x + icon_w + icon_gap + text_w + pad_x;
        const int h = std::max(font.line_height + 2,
                               icon != nullptr ? (icon->height + 4) : 0);
        const int y = oy + JsonInt(node, "y");
        const int x = (cJSON_GetObjectItem(node, "right_x") != nullptr)
                          ? (ox + JsonInt(node, "right_x") - w)
                          : (ox + JsonInt(node, "x"));
        const bool fg_black = !filled;
        if (filled) {
            canvas.FillRoundRect(x, y, w, h, 3, true);
        } else {
            canvas.RoundRect(x, y, w, h, 3, true);
        }
        int cursor_x = x + pad_x;
        if (icon != nullptr) {
            const int icon_y = y + (h - icon->height) / 2;
            canvas.DrawBitmap1bpp(cursor_x, icon_y, icon->width, icon->height,
                                  icon->bitmap.data(), fg_black);
            cursor_x += icon->width + icon_gap;
        }
        const int text_y = y + (h - font.line_height) / 2;
        canvas.TextUtf8(cursor_x, text_y, txt.c_str(), font, fg_black);
    } else if (std::strcmp(op, "icon") == 0) {
        std::string icon_name = JsonStr(node, "name", "");
        const char* name_var = JsonStr(node, "name_var", "");
        if (name_var[0] != '\0') {
            auto n_it = vars.find(name_var);
            if (n_it != vars.end() && !n_it->second.empty()) {
                icon_name = n_it->second;
            }
        }
        const char* name = icon_name.c_str();
        const int x = ox + JsonInt(node, "x");
        const int y = oy + JsonInt(node, "y");
        if (std::strcmp(name, "pin12") == 0) {
            canvas.DrawBitmap1bpp(x, y, note4_weather_icons::kMicroSize,
                                  note4_weather_icons::kMicroSize,
                                  note4_weather_icons::kLocationPin12, black);
        } else if (std::strcmp(name, "drop12") == 0) {
            canvas.DrawBitmap1bpp(x, y, note4_weather_icons::kMicroSize,
                                  note4_weather_icons::kMicroSize,
                                  note4_weather_icons::kHumidityDrop12, black);
        } else if (const BundledAsset* a = FindAsset(name)) {
            canvas.DrawBitmap1bpp(x, y, a->width, a->height,
                                  a->bitmap.data(), black);
        }
    } else if (std::strcmp(op, "weather_icon") == 0) {
        const char* wmo_var = JsonStr(node, "wmo_var", "weather.wmo");
        auto it = vars.find(wmo_var);
        const int wmo = (it != vars.end()) ? std::atoi(it->second.c_str()) : 2;
        const WeatherIconId icon = WmoToIcon(wmo);
        const int sz = JsonInt(node, "size", 48);
        const int x = ox + JsonInt(node, "x");
        const int y = oy + JsonInt(node, "y");
        if (sz == 24) {
            canvas.DrawBitmap1bpp(
                x, y, note4_weather_icons::kSize24, note4_weather_icons::kSize24,
                note4_weather_icons::kIcons24[static_cast<size_t>(icon)], black);
        } else {
            canvas.DrawBitmap1bpp(
                x, y, note4_weather_icons::kSize48, note4_weather_icons::kSize48,
                note4_weather_icons::kIcons48[static_cast<size_t>(icon)], black);
        }
    } else if (std::strcmp(op, "temp_hero") == 0) {
        const char* tvar = JsonStr(node, "temp_var", "weather.temp");
        auto it = vars.find(tvar);
        const std::string tval = (it != vars.end()) ? it->second : "--";
        const int rx = ox + JsonInt(node, "right_x", 388);
        const int y = oy + JsonInt(node, "y", 43);
        const char* unit = "°C";
        const int unit_w = canvas.MeasureUtf8(unit, Note4FontNum15());
        canvas.TextUtf8Right(rx, y + 5, unit, Note4FontNum15(), true);
        canvas.TextUtf8Right(rx - unit_w - 1, y, tval.c_str(),
                             Note4FontTemp42(), true, -1);
    } else if (std::strcmp(op, "aqi_badge") == 0) {
        const int rx = ox + JsonInt(node, "right_x", 388);
        const int y = oy + JsonInt(node, "y", 116);
        auto v_it = vars.find(JsonStr(node, "valid_var", "weather.aqi_valid"));
        const bool valid = (v_it == vars.end()) || IsTruthy(v_it->second);
        if (!valid) {
            canvas.TextUtf8Right(rx, y, "AQI --", Note4FontZh12(), true);
            return;
        }
        auto a_it = vars.find(JsonStr(node, "aqi_var", "weather.aqi"));
        auto l_it = vars.find(JsonStr(node, "level_var", "weather.aqi_level"));
        const std::string aqi = (a_it != vars.end()) ? a_it->second : "--";
        const std::string lvl = (l_it != vars.end()) ? l_it->second : "优";

        const int tag_w = canvas.MeasureUtf8(lvl.c_str(), Note4FontZh12());
        const int badge_w = tag_w + 8;
        const int badge_x = rx - badge_w;
        canvas.FillRoundRect(badge_x, y - 1, badge_w, 16, 3, true);
        canvas.TextUtf8(badge_x + 4, y, lvl.c_str(), Note4FontZh12(), false);
        const std::string aqi_str = "AQI " + aqi;
        canvas.TextUtf8Right(badge_x - 4, y, aqi_str.c_str(), Note4FontZh12(),
                             true);
    } else if (std::strcmp(op, "weather_pair") == 0) {
        const int cx = ox + JsonInt(node, "cx", 66);
        const int y = oy + JsonInt(node, "y", 173);
        auto w_it = vars.find(JsonStr(node, "wmo_var", "forecast.0.wmo"));
        auto l_it = vars.find(JsonStr(node, "label_var", "forecast.0.short"));
        const int wmo = (w_it != vars.end()) ? std::atoi(w_it->second.c_str()) : 0;
        const std::string lbl =
            (l_it != vars.end()) ? l_it->second : WmoToShortLabelZh(wmo);
        const WeatherIconId icon = WmoToIcon(wmo);
        const int lbl_w = canvas.MeasureUtf8(lbl.c_str(), Note4FontZh12());
        const int pair_w = note4_weather_icons::kSize24 + 5 + lbl_w;
        const int px = cx - pair_w / 2;
        canvas.DrawBitmap1bpp(
            px, y, note4_weather_icons::kSize24, note4_weather_icons::kSize24,
            note4_weather_icons::kIcons24[static_cast<size_t>(icon)], true);
        canvas.TextUtf8(px + note4_weather_icons::kSize24 + 5, y + 5,
                        lbl.c_str(), Note4FontZh12(), true);
    } else if (std::strcmp(op, "progress_bar") == 0) {
        const int x = ox + JsonInt(node, "x");
        const int y = oy + JsonInt(node, "y");
        const int w = JsonInt(node, "w", 100);
        const int h = JsonInt(node, "h", 12);
        auto p_it = vars.find(JsonStr(node, "percent_var", ""));
        const int pct =
            std::clamp((p_it != vars.end()) ? std::atoi(p_it->second.c_str()) : 0,
                       0, 100);
        canvas.RoundRect(x, y, w, h, 3, true);
        const int inner_w = std::max(0, w - 4);
        const int fill_w = (pct * inner_w + 50) / 100;
        if (fill_w > 0) {
            canvas.FillRoundRect(x + 2, y + 2, fill_w, std::max(1, h - 4), 2,
                                 true);
        }
    } else if (std::strcmp(op, "cond_if") == 0) {
        const char* var_name = JsonStr(node, "var", "");
        auto it = vars.find(var_name);
        const cJSON* eq_item = cJSON_GetObjectItem(node, "eq");
        bool cond = false;
        if (cJSON_IsString(eq_item) && eq_item->valuestring != nullptr) {
            cond = (it != vars.end()) && (it->second == eq_item->valuestring);
        } else {
            cond = (it != vars.end()) && IsTruthy(it->second);
        }
        const cJSON* branch = cJSON_GetObjectItem(
            node, cond ? "children" : "else_children");
        if (branch != nullptr && depth < kMaxLayoutDepth) {
            ExecuteLayoutArray(canvas, rect, branch, vars, depth + 1);
        }
    }
}

bool Note4DesktopPlugin::HasDataSourceType(const char* type) const {
    if (type == nullptr || type[0] == '\0') {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& ds : data_sources_) {
        if (ds.type == type) {
            return true;
        }
    }
    return false;
}

Note4WeatherSnapshot Note4DesktopPlugin::LastWeather() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_weather_;
}
