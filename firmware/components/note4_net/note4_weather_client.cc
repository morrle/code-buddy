#include "note4_weather_client.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>

#include "cJSON.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "note4_ed25519.h"
#include "note4_http.h"
#include "note4_lunar.h"
#include "nvs.h"

namespace note4_weather {

namespace {

constexpr char kTag[] = "note4_weather";
constexpr char kCacheNamespace[] = "note4_wth";
constexpr char kCacheKey[] = "snap_v2";
constexpr uint32_t kCacheMagic = 0x4E345754U;  // "N4WT"
constexpr uint16_t kCacheVersion = 1;
constexpr size_t kMaxHttpBody = 16384;

struct CachedWeatherBlob {
    uint32_t magic = kCacheMagic;
    uint16_t version = kCacheVersion;
    uint16_t payload_size = sizeof(Note4WeatherSnapshot);
    Note4WeatherSnapshot snapshot = {};
};

int WeekdayFromYmd(int year, int month, int day) {
    if (month < 1 || month > 12 || day < 1 || day > 31) {
        return 0;
    }
    static constexpr int kOffsets[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (month < 3) {
        year -= 1;
    }
    return (year + year / 4 - year / 100 + year / 400 +
            kOffsets[month - 1] + day) %
           7;
}

void FillForecastDateLabel(int forecast_idx, const char* iso_date,
                           Note4ForecastDay* dst) {
    if (iso_date == nullptr || dst == nullptr) return;
    int y = 0, m = 0, d = 0;
    if (std::sscanf(iso_date, "%d-%d-%d", &y, &m, &d) == 3) {
        std::snprintf(dst->date_str, sizeof(dst->date_str), "%02d/%02d", m, d);
        if (forecast_idx == 0) {
            std::snprintf(dst->label, sizeof(dst->label), "明天");
        } else {
            const int wday = WeekdayFromYmd(y, m, d);
            std::snprintf(dst->label, sizeof(dst->label), "%s",
                          Note4WeekdayShortZh(wday));
        }
    }
}

int JsonToInt(const cJSON* item, int fallback = 0) {
    if (item == nullptr) return fallback;
    if (cJSON_IsNumber(item)) {
        return static_cast<int>(std::lround(item->valuedouble));
    }
    if (cJSON_IsString(item) && item->valuestring != nullptr &&
        item->valuestring[0] != '\0') {
        return static_cast<int>(
            std::lround(std::strtod(item->valuestring, nullptr)));
    }
    return fallback;
}

// Map QWeather icon code (100..999) to WMO weather code for 1bpp UI icons/labels.
int QWeatherIconToWmo(int icon) {
    if (icon == 100 || icon == 150) return 0;               // 晴
    if (icon == 101 || icon == 102 || icon == 103 ||
        icon == 151 || icon == 152 || icon == 153) return 2;  // 多云
    if (icon == 104) return 3;                                // 阴
    if (icon >= 302 && icon <= 304) return 95;                // 雷阵雨
    if (icon == 300 || icon == 301 || icon == 305 || icon == 309) return 61;  // 小雨/阵雨
    if (icon == 306 || icon == 350 || icon == 399) return 63;  // 中雨
    if ((icon >= 307 && icon <= 318) || icon == 351) return 65;  // 大雨/暴雨
    if (icon == 400 || icon == 404 || icon == 407 || icon == 457) return 71;  // 小雪/雨夹雪
    if (icon == 401 || icon == 405 || icon == 406 || icon == 499) return 73;  // 中雪
    if (icon == 402 || icon == 403 || icon == 408 || icon == 409 ||
        icon == 410 || icon == 456) return 75;                // 大雪/暴雪
    if (icon >= 500 && icon <= 515) return 45;                // 雾/霾/扬沙
    return 2;
}

std::string NormalizeHost(const char* raw_host) {
    std::string host = raw_host != nullptr ? raw_host : "";
    if (host.rfind("https://", 0) == 0) {
        host.erase(0, 8);
    } else if (host.rfind("http://", 0) == 0) {
        host.erase(0, 7);
    }
    while (!host.empty() && host.back() == '/') {
        host.pop_back();
    }
    return host;
}

bool ParseQWeatherAirV1(const std::string& body, Note4WeatherSnapshot* out) {
    cJSON* root = cJSON_Parse(body.c_str());
    if (root == nullptr) return false;
    bool ok = false;
    cJSON* indexes = cJSON_GetObjectItem(root, "indexes");
    if (cJSON_IsArray(indexes) && cJSON_GetArraySize(indexes) > 0) {
        const int n = cJSON_GetArraySize(indexes);
        cJSON* chosen = cJSON_GetArrayItem(indexes, 0);
        // Prefer China MEP AQI ("cn-mee") if present.
        for (int i = 0; i < n; ++i) {
            cJSON* item = cJSON_GetArrayItem(indexes, i);
            cJSON* code = cJSON_IsObject(item)
                              ? cJSON_GetObjectItem(item, "code")
                              : nullptr;
            if (cJSON_IsString(code) &&
                std::strcmp(code->valuestring, "cn-mee") == 0) {
                chosen = item;
                break;
            }
        }
        if (cJSON_IsObject(chosen)) {
            cJSON* aqi = cJSON_GetObjectItem(chosen, "aqi");
            if (aqi != nullptr) {
                out->current_aqi = JsonToInt(aqi, out->current_aqi);
                out->aqi_valid = true;
                ok = true;
            }
        }
    }
    cJSON_Delete(root);
    return ok;
}

bool ParseQWeatherAirV7(const std::string& body, Note4WeatherSnapshot* out) {
    cJSON* root = cJSON_Parse(body.c_str());
    if (root == nullptr) return false;
    bool ok = false;
    cJSON* code = cJSON_GetObjectItem(root, "code");
    cJSON* anow = cJSON_GetObjectItem(root, "now");
    if (cJSON_IsString(code) && std::strcmp(code->valuestring, "200") == 0 &&
        cJSON_IsObject(anow)) {
        cJSON* aqi = cJSON_GetObjectItem(anow, "aqi");
        if (aqi != nullptr) {
            out->current_aqi = JsonToInt(aqi, out->current_aqi);
            out->aqi_valid = true;
            ok = true;
        }
    }
    cJSON_Delete(root);
    return ok;
}

}  // namespace

esp_err_t FetchWeather(const Note4Config& config,
                       Note4WeatherSnapshot* out_snapshot, int timeout_ms) {
    if (out_snapshot == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!config.IsWeatherActivated()) {
        ESP_LOGI(kTag,
                 "QWeather inactive; activate via 'code-buddy weather set'");
        return ESP_ERR_INVALID_STATE;
    }

    const std::string host = NormalizeHost(config.qweather_api_host);
    if (host.empty()) {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t seed[note4_ed25519::kSeedBytes] = {};
    if (!note4_ed25519::DecodeSeedHex(config.qweather_private_key, seed)) {
        ESP_LOGE(kTag, "invalid QWeather Ed25519 private key in NVS");
        return ESP_ERR_INVALID_STATE;
    }

    const int64_t now_epoch = static_cast<int64_t>(std::time(nullptr));
    std::string jwt;
    if (!note4_ed25519::BuildQWeatherJwt(config.qweather_developer_id,
                                         config.qweather_project_id,
                                         config.qweather_key_id, seed,
                                         now_epoch, &jwt)) {
        ESP_LOGE(kTag,
                 "failed to sign QWeather JWT (epoch=%lld; check system clock)",
                 static_cast<long long>(now_epoch));
        return ESP_ERR_INVALID_STATE;
    }

    const int total_budget_ms = timeout_ms > 0 ? timeout_ms : 10000;
    const int64_t deadline_us =
        esp_timer_get_time() + static_cast<int64_t>(total_budget_ms) * 1000LL;
    auto remaining_ms = [&]() {
        return static_cast<int>((deadline_us - esp_timer_get_time()) / 1000LL);
    };

    Note4WeatherSnapshot fresh = *out_snapshot;
    char url[256] = {};

    // 1. Current weather (/v7/weather/now)
    std::snprintf(url, sizeof(url),
                  "https://%s/v7/weather/now?location=%.2f,%.2f",
                  host.c_str(), config.longitude, config.latitude);
    std::string body;
    esp_err_t err = note4_http::Get(url, &body, total_budget_ms, kMaxHttpBody,
                                    jwt.c_str());
    if (err != ESP_OK) {
        return err;
    }

    cJSON* root = cJSON_Parse(body.c_str());
    if (root == nullptr) {
        ESP_LOGW(kTag, "failed to parse QWeather now JSON");
        return ESP_ERR_INVALID_RESPONSE;
    }
    cJSON* code = cJSON_GetObjectItem(root, "code");
    cJSON* now = cJSON_GetObjectItem(root, "now");
    if (!cJSON_IsString(code) || std::strcmp(code->valuestring, "200") != 0 ||
        !cJSON_IsObject(now)) {
        ESP_LOGW(kTag, "QWeather /v7/weather/now returned code=%s",
                 cJSON_IsString(code) ? code->valuestring : "unknown");
        cJSON_Delete(root);
        return ESP_ERR_INVALID_RESPONSE;
    }
    fresh.current_temp =
        JsonToInt(cJSON_GetObjectItem(now, "temp"), fresh.current_temp);
    fresh.current_humidity =
        JsonToInt(cJSON_GetObjectItem(now, "humidity"), fresh.current_humidity);
    fresh.current_wmo_code =
        QWeatherIconToWmo(JsonToInt(cJSON_GetObjectItem(now, "icon"), 101));
    cJSON_Delete(root);

    // 2. Daily forecast (/v7/weather/7d for full 3 future days; fallback /v7/weather/3d)
    if (remaining_ms() >= 1200) {
        std::snprintf(url, sizeof(url),
                      "https://%s/v7/weather/7d?location=%.2f,%.2f",
                      host.c_str(), config.longitude, config.latitude);
        body.clear();
        if (note4_http::Get(url, &body, remaining_ms(), kMaxHttpBody,
                            jwt.c_str()) != ESP_OK &&
            remaining_ms() >= 1000) {
            std::snprintf(url, sizeof(url),
                          "https://%s/v7/weather/3d?location=%.2f,%.2f",
                          host.c_str(), config.longitude, config.latitude);
            body.clear();
            note4_http::Get(url, &body, remaining_ms(), kMaxHttpBody,
                            jwt.c_str());
        }
        if (!body.empty()) {
            cJSON* droot = cJSON_Parse(body.c_str());
            if (droot != nullptr) {
                cJSON* daily = cJSON_GetObjectItem(droot, "daily");
                if (cJSON_IsArray(daily)) {
                    const int n = cJSON_GetArraySize(daily);
                    for (int i = 0; i < 3; ++i) {
                        const int idx = i + 1;
                        if (idx >= n) break;
                        cJSON* item = cJSON_GetArrayItem(daily, idx);
                        if (!cJSON_IsObject(item)) continue;
                        cJSON* fx_date = cJSON_GetObjectItem(item, "fxDate");
                        if (cJSON_IsString(fx_date)) {
                            FillForecastDateLabel(i, fx_date->valuestring,
                                                  &fresh.forecast[i]);
                        }
                        fresh.forecast[i].wmo_code = QWeatherIconToWmo(
                            JsonToInt(cJSON_GetObjectItem(item, "iconDay"), 101));
                        fresh.forecast[i].temp_max =
                            JsonToInt(cJSON_GetObjectItem(item, "tempMax"), 0);
                        fresh.forecast[i].temp_min =
                            JsonToInt(cJSON_GetObjectItem(item, "tempMin"), 0);
                    }
                }
                cJSON_Delete(droot);
            }
        }
    }

    // 3. Optional Air Quality (try /airquality/v1/current/{lat}/{lon}, fallback /v7/air/now).
    //    If both endpoints reject this credential (e.g. HTTP 403 on plans without AQI),
    //    skip repeated probes for the same host until reboot/reconfig to save ~2s per sync.
    static std::string s_aqi_disabled_host;
    if (s_aqi_disabled_host != host && remaining_ms() >= 1000) {
        std::snprintf(url, sizeof(url),
                      "https://%s/airquality/v1/current/%.2f/%.2f",
                      host.c_str(), config.latitude, config.longitude);
        body.clear();
        bool aqi_ok = false;
        const esp_err_t v1_err = note4_http::Get(
            url, &body, remaining_ms(), kMaxHttpBody, jwt.c_str());
        if (v1_err == ESP_OK) {
            aqi_ok = ParseQWeatherAirV1(body, &fresh);
        }
        esp_err_t v7_err = ESP_OK;
        if (!aqi_ok && remaining_ms() >= 1000) {
            std::snprintf(url, sizeof(url),
                          "https://%s/v7/air/now?location=%.2f,%.2f",
                          host.c_str(), config.longitude, config.latitude);
            body.clear();
            v7_err = note4_http::Get(url, &body, remaining_ms(), kMaxHttpBody,
                                     jwt.c_str());
            if (v7_err == ESP_OK) {
                aqi_ok = ParseQWeatherAirV7(body, &fresh);
            }
        }
        if (!aqi_ok && v1_err == ESP_FAIL && v7_err == ESP_FAIL) {
            s_aqi_disabled_host = host;
            ESP_LOGW(kTag,
                     "QWeather AQI unavailable (HTTP error) for %s; skipping future AQI probes",
                     host.c_str());
        }
    }

    fresh.valid = true;
    fresh.updated_epoch = static_cast<int64_t>(std::time(nullptr));
    *out_snapshot = fresh;
    ESP_LOGI(kTag, "QWeather JWT updated: temp=%dC hum=%d%% wmo=%d aqi=%d",
             fresh.current_temp, fresh.current_humidity,
             fresh.current_wmo_code, fresh.current_aqi);
    return ESP_OK;
}

esp_err_t SaveCache(const Note4WeatherSnapshot& snapshot) {
    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(kCacheNamespace, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    CachedWeatherBlob blob;
    blob.snapshot = snapshot;
    err = nvs_set_blob(handle, kCacheKey, &blob, sizeof(blob));
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

esp_err_t LoadCache(Note4WeatherSnapshot* out_snapshot) {
    if (out_snapshot == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(kCacheNamespace, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        return err;
    }
    size_t len = sizeof(CachedWeatherBlob);
    CachedWeatherBlob blob = {};
    err = nvs_get_blob(handle, kCacheKey, &blob, &len);
    nvs_close(handle);
    if (err == ESP_OK && len == sizeof(CachedWeatherBlob) &&
        blob.magic == kCacheMagic && blob.version == kCacheVersion &&
        blob.payload_size == sizeof(Note4WeatherSnapshot) &&
        blob.snapshot.valid) {
        *out_snapshot = blob.snapshot;
        return ESP_OK;
    }
    return ESP_ERR_NOT_FOUND;
}

}  // namespace note4_weather
