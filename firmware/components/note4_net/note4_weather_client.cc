#include "note4_weather_client.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "note4_lunar.h"
#include "nvs.h"

namespace note4_weather {

namespace {

constexpr char kTag[] = "note4_weather";
constexpr char kCacheNamespace[] = "note4_wth";
constexpr char kCacheKey[] = "snap_v1";
constexpr size_t kMaxHttpBody = 16384;

esp_err_t HttpGetJson(const char* url, std::string* out_body, int timeout_ms) {
    if (url == nullptr || out_body == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    out_body->clear();

    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.timeout_ms = timeout_ms > 0 ? timeout_ms : 10000;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.buffer_size = 2048;
    cfg.buffer_size_tx = 1024;
    cfg.event_handler = [](esp_http_client_event_t* evt) -> esp_err_t {
        if (evt->event_id == HTTP_EVENT_ON_DATA && evt->user_data != nullptr &&
            evt->data != nullptr && evt->data_len > 0) {
            auto* body = static_cast<std::string*>(evt->user_data);
            if (body->size() + static_cast<size_t>(evt->data_len) <= kMaxHttpBody) {
                body->append(static_cast<const char*>(evt->data),
                             static_cast<size_t>(evt->data_len));
            }
        }
        return ESP_OK;
    };
    cfg.user_data = out_body;

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == nullptr) {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = esp_http_client_perform(client);
    const int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    if (err != ESP_OK) {
        ESP_LOGW(kTag, "HTTP GET failed (%s): %s", url, esp_err_to_name(err));
        return err;
    }
    if (status != 200) {
        ESP_LOGW(kTag, "HTTP GET unexpected status %d for %s", status, url);
        return ESP_FAIL;
    }
    return ESP_OK;
}

int WeekdayFromYmd(int year, int month, int day) {
    // Sakamoto's algorithm: returns 0=Sunday .. 6=Saturday.
    static constexpr int kOffsets[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (month < 3) {
        year -= 1;
    }
    return (year + year / 4 - year / 100 + year / 400 +
            kOffsets[month - 1] + day) %
           7;
}

bool ParseForecastJson(const std::string& body, Note4WeatherSnapshot* out) {
    cJSON* root = cJSON_Parse(body.c_str());
    if (root == nullptr) {
        ESP_LOGW(kTag, "failed to parse forecast JSON");
        return false;
    }

    bool ok = false;
    cJSON* current = cJSON_GetObjectItem(root, "current");
    cJSON* daily = cJSON_GetObjectItem(root, "daily");
    if (cJSON_IsObject(current) && cJSON_IsObject(daily)) {
        cJSON* temp = cJSON_GetObjectItem(current, "temperature_2m");
        cJSON* hum = cJSON_GetObjectItem(current, "relative_humidity_2m");
        cJSON* wcode = cJSON_GetObjectItem(current, "weather_code");

        if (cJSON_IsNumber(temp) && cJSON_IsNumber(hum) &&
            cJSON_IsNumber(wcode)) {
            out->current_temp = static_cast<int>(std::lround(temp->valuedouble));
            out->current_humidity =
                static_cast<int>(std::lround(hum->valuedouble));
            out->current_wmo_code = wcode->valueint;
            ok = true;
        }

        cJSON* dates = cJSON_GetObjectItem(daily, "time");
        cJSON* codes = cJSON_GetObjectItem(daily, "weather_code");
        cJSON* tmax = cJSON_GetObjectItem(daily, "temperature_2m_max");
        cJSON* tmin = cJSON_GetObjectItem(daily, "temperature_2m_min");
        if (ok && cJSON_IsArray(dates) && cJSON_IsArray(codes) &&
            cJSON_IsArray(tmax) && cJSON_IsArray(tmin)) {
            const int n = cJSON_GetArraySize(dates);
            // Index 0 is today; indices 1, 2, 3 are the next 3 days.
            for (int i = 0; i < 3; ++i) {
                const int idx = i + 1;
                if (idx >= n) {
                    break;
                }
                cJSON* d_item = cJSON_GetArrayItem(dates, idx);
                cJSON* c_item = cJSON_GetArrayItem(codes, idx);
                cJSON* hi_item = cJSON_GetArrayItem(tmax, idx);
                cJSON* lo_item = cJSON_GetArrayItem(tmin, idx);
                if (!cJSON_IsString(d_item) || !cJSON_IsNumber(c_item) ||
                    !cJSON_IsNumber(hi_item) || !cJSON_IsNumber(lo_item)) {
                    continue;
                }
                int y = 0, m = 0, d = 0;
                if (std::sscanf(d_item->valuestring, "%d-%d-%d", &y, &m, &d) ==
                    3) {
                    std::snprintf(out->forecast[i].date_str,
                                  sizeof(out->forecast[i].date_str),
                                  "%02d/%02d", m, d);
                    if (i == 0) {
                        std::snprintf(out->forecast[i].label,
                                      sizeof(out->forecast[i].label), "明天");
                    } else {
                        const int wday = WeekdayFromYmd(y, m, d);
                        std::snprintf(out->forecast[i].label,
                                      sizeof(out->forecast[i].label), "%s",
                                      Note4WeekdayShortZh(wday));
                    }
                }
                out->forecast[i].wmo_code = c_item->valueint;
                out->forecast[i].temp_max =
                    static_cast<int>(std::lround(hi_item->valuedouble));
                out->forecast[i].temp_min =
                    static_cast<int>(std::lround(lo_item->valuedouble));
            }
        }
    }

    cJSON_Delete(root);
    return ok;
}

bool ParseAirQualityJson(const std::string& body, Note4WeatherSnapshot* out) {
    cJSON* root = cJSON_Parse(body.c_str());
    if (root == nullptr) {
        return false;
    }
    bool ok = false;
    cJSON* current = cJSON_GetObjectItem(root, "current");
    if (cJSON_IsObject(current)) {
        cJSON* us_aqi = cJSON_GetObjectItem(current, "us_aqi");
        cJSON* eu_aqi = cJSON_GetObjectItem(current, "european_aqi");
        if (cJSON_IsNumber(us_aqi)) {
            out->current_aqi =
                static_cast<int>(std::lround(us_aqi->valuedouble));
            out->aqi_valid = true;
            ok = true;
        } else if (cJSON_IsNumber(eu_aqi)) {
            out->current_aqi =
                static_cast<int>(std::lround(eu_aqi->valuedouble));
            out->aqi_valid = true;
            ok = true;
        }
    }
    cJSON_Delete(root);
    return ok;
}

}  // namespace

esp_err_t FetchOpenMeteo(double latitude, double longitude,
                         Note4WeatherSnapshot* out_snapshot,
                         int timeout_ms) {
    if (out_snapshot == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }

    char forecast_url[320] = {};
    std::snprintf(
        forecast_url, sizeof(forecast_url),
        "https://api.open-meteo.com/v1/forecast?"
        "latitude=%.4f&longitude=%.4f"
        "&current=temperature_2m,relative_humidity_2m,weather_code"
        "&daily=weather_code,temperature_2m_max,temperature_2m_min"
        "&timezone=Asia%%2FShanghai&forecast_days=4",
        latitude, longitude);

    std::string body;
    esp_err_t err = HttpGetJson(forecast_url, &body, timeout_ms);
    if (err != ESP_OK) {
        return err;
    }

    Note4WeatherSnapshot fresh = *out_snapshot;
    if (!ParseForecastJson(body, &fresh)) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    char aqi_url[256] = {};
    std::snprintf(
        aqi_url, sizeof(aqi_url),
        "https://air-quality-api.open-meteo.com/v1/air-quality?"
        "latitude=%.4f&longitude=%.4f&current=us_aqi,european_aqi",
        latitude, longitude);

    std::string aqi_body;
    if (HttpGetJson(aqi_url, &aqi_body, timeout_ms) == ESP_OK) {
        ParseAirQualityJson(aqi_body, &fresh);
    } else {
        ESP_LOGW(kTag, "AQI request failed; keeping previous AQI value");
    }

    fresh.valid = true;
    fresh.updated_epoch = static_cast<int64_t>(std::time(nullptr));
    *out_snapshot = fresh;

    ESP_LOGI(kTag, "Open-Meteo updated: temp=%dC hum=%d%% wmo=%d aqi=%d",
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
    err = nvs_set_blob(handle, kCacheKey, &snapshot, sizeof(snapshot));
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
    size_t len = sizeof(Note4WeatherSnapshot);
    Note4WeatherSnapshot cached = {};
    err = nvs_get_blob(handle, kCacheKey, &cached, &len);
    nvs_close(handle);
    if (err == ESP_OK && len == sizeof(Note4WeatherSnapshot) && cached.valid) {
        *out_snapshot = cached;
        return ESP_OK;
    }
    return ESP_ERR_NOT_FOUND;
}

}  // namespace note4_weather
