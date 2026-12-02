#include "note4_config.h"

#include <algorithm>
#include <cstring>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

namespace {

constexpr char kTag[] = "note4_config";
constexpr char kNamespace[] = "note4_cfg";

void LoadString(nvs_handle_t handle, const char* key, char* dst, size_t dst_size) {
    size_t len = dst_size;
    esp_err_t err = nvs_get_str(handle, key, dst, &len);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(kTag, "nvs_get_str(%s) failed: %s", key, esp_err_to_name(err));
    }
}

void LoadDouble(nvs_handle_t handle, const char* key, double* dst) {
    size_t len = sizeof(double);
    double val = *dst;
    esp_err_t err = nvs_get_blob(handle, key, &val, &len);
    if (err == ESP_OK && len == sizeof(double)) {
        *dst = val;
    }
}

void LoadBool(nvs_handle_t handle, const char* key, bool* dst) {
    uint8_t val = *dst ? 1 : 0;
    if (nvs_get_u8(handle, key, &val) == ESP_OK) {
        *dst = (val != 0);
    }
}

void LoadU8(nvs_handle_t handle, const char* key, uint8_t* dst) {
    uint8_t val = *dst;
    if (nvs_get_u8(handle, key, &val) == ESP_OK) {
        *dst = val;
    }
}

void LoadU16(nvs_handle_t handle, const char* key, uint16_t* dst) {
    uint16_t val = *dst;
    if (nvs_get_u16(handle, key, &val) == ESP_OK) {
        *dst = val;
    }
}

void LoadU32(nvs_handle_t handle, const char* key, uint32_t* dst) {
    uint32_t val = *dst;
    if (nvs_get_u32(handle, key, &val) == ESP_OK) {
        *dst = val;
    }
}

}  // namespace

void Note4ConfigStore::FillDefaults(Note4Config* config) {
    if (config == nullptr) {
        return;
    }
    *config = Note4Config{};
    std::strncpy(config->location_name, Note4Config::kDefaultLocationName,
                 sizeof(config->location_name) - 1);
}

esp_err_t Note4ConfigStore::Init() {
    if (initialized_) {
        return ESP_OK;
    }
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES ||
        err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(kTag, "erasing NVS partition due to %s", esp_err_to_name(err));
        err = nvs_flash_erase();
        if (err == ESP_OK) {
            err = nvs_flash_init();
        }
    }
    if (err == ESP_OK) {
        initialized_ = true;
    }
    return err;
}

esp_err_t Note4ConfigStore::Load(Note4Config* out_config) const {
    if (out_config == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    FillDefaults(out_config);

    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(kNamespace, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK;
    }
    if (err != ESP_OK) {
        return err;
    }

    LoadString(handle, "wifi_ssid", out_config->wifi_ssid,
               sizeof(out_config->wifi_ssid));
    LoadString(handle, "wifi_pass", out_config->wifi_password,
               sizeof(out_config->wifi_password));
    LoadString(handle, "loc_name", out_config->location_name,
               sizeof(out_config->location_name));
    LoadDouble(handle, "loc_lat", &out_config->latitude);
    LoadDouble(handle, "loc_lon", &out_config->longitude);

    LoadString(handle, "qw_host", out_config->qweather_api_host,
               sizeof(out_config->qweather_api_host));
    LoadString(handle, "qw_iss", out_config->qweather_developer_id,
               sizeof(out_config->qweather_developer_id));
    LoadString(handle, "qw_sub", out_config->qweather_project_id,
               sizeof(out_config->qweather_project_id));
    LoadString(handle, "qw_kid", out_config->qweather_key_id,
               sizeof(out_config->qweather_key_id));
    LoadString(handle, "qw_priv", out_config->qweather_private_key,
               sizeof(out_config->qweather_private_key));

    LoadU8(handle, "volume", &out_config->volume);
    out_config->volume = std::min<uint8_t>(out_config->volume, 100);
    LoadBool(handle, "h_chime", &out_config->hourly_chime);

    LoadBool(handle, "g_bold", &out_config->global_bold);
    LoadU8(handle, "def_page", &out_config->default_page);
    LoadBool(handle, "sh_lunar", &out_config->show_lunar);
    LoadU32(handle, "vis_mask", &out_config->visible_pages_mask);
    if (out_config->visible_pages_mask == 0) {
        out_config->visible_pages_mask = 0x01U;
    }
    LoadU16(handle, "sw_int", &out_config->switch_interval_min);

    LoadBool(handle, "use_24h", &out_config->use_24h);

    LoadBool(handle, "stb_net", &out_config->standby_network);
    uint8_t wm = static_cast<uint8_t>(out_config->wifi_mode);
    LoadU8(handle, "wifi_mode", &wm);
    if (wm <= static_cast<uint8_t>(Note4WifiMode::kOffline)) {
        out_config->wifi_mode = static_cast<Note4WifiMode>(wm);
    }
    LoadU16(handle, "refresh_m", &out_config->refresh_interval_min);
    if (out_config->refresh_interval_min == 0) {
        out_config->refresh_interval_min = Note4Config::kDefaultRefreshIntervalMin;
    }

    LoadBool(handle, "led_en", &out_config->led_enabled);
    LoadBool(handle, "log_en", &out_config->log_enabled);

    nvs_close(handle);
    return ESP_OK;
}

esp_err_t Note4ConfigStore::Save(const Note4Config& config) const {
    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(kNamespace, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }

    auto set_ok = [&](esp_err_t e) {
        if (err == ESP_OK) err = e;
    };

    set_ok(nvs_set_str(handle, "wifi_ssid", config.wifi_ssid));
    set_ok(nvs_set_str(handle, "wifi_pass", config.wifi_password));
    set_ok(nvs_set_str(handle, "loc_name", config.location_name));
    set_ok(nvs_set_blob(handle, "loc_lat", &config.latitude, sizeof(double)));
    set_ok(nvs_set_blob(handle, "loc_lon", &config.longitude, sizeof(double)));

    set_ok(nvs_set_str(handle, "qw_host", config.qweather_api_host));
    set_ok(nvs_set_str(handle, "qw_iss", config.qweather_developer_id));
    set_ok(nvs_set_str(handle, "qw_sub", config.qweather_project_id));
    set_ok(nvs_set_str(handle, "qw_kid", config.qweather_key_id));
    set_ok(nvs_set_str(handle, "qw_priv", config.qweather_private_key));

    set_ok(nvs_set_u8(handle, "volume", std::min<uint8_t>(config.volume, 100)));
    set_ok(nvs_set_u8(handle, "h_chime", config.hourly_chime ? 1 : 0));

    set_ok(nvs_set_u8(handle, "g_bold", config.global_bold ? 1 : 0));
    set_ok(nvs_set_u8(handle, "def_page", config.default_page));
    set_ok(nvs_set_u8(handle, "sh_lunar", config.show_lunar ? 1 : 0));
    set_ok(nvs_set_u32(handle, "vis_mask",
                       config.visible_pages_mask ? config.visible_pages_mask : 0x01U));
    set_ok(nvs_set_u16(handle, "sw_int", config.switch_interval_min));

    set_ok(nvs_set_u8(handle, "use_24h", config.use_24h ? 1 : 0));

    set_ok(nvs_set_u8(handle, "stb_net", config.standby_network ? 1 : 0));
    set_ok(nvs_set_u8(handle, "wifi_mode", static_cast<uint8_t>(config.wifi_mode)));
    set_ok(nvs_set_u16(handle, "refresh_m", config.refresh_interval_min));

    set_ok(nvs_set_u8(handle, "led_en", config.led_enabled ? 1 : 0));
    set_ok(nvs_set_u8(handle, "log_en", config.log_enabled ? 1 : 0));

    set_ok(nvs_commit(handle));
    nvs_close(handle);
    return err;
}

esp_err_t Note4ConfigStore::ResetFactory() const {
    ESP_LOGW(kTag, "erasing all NVS data for factory reset");
    esp_err_t err = nvs_flash_erase();
    if (err == ESP_OK) {
        err = nvs_flash_init();
    }
    return err;
}
