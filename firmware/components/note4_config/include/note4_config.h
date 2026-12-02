#ifndef NOTE4_CONFIG_H_
#define NOTE4_CONFIG_H_

#include <cstdint>

#include "esp_err.h"

enum class Note4WifiMode : uint8_t {
    kOnDemand = 0,   // 按需省电（同步后断开）
    kAlwaysOn = 1,   // 常连模式（保持在线）
    kOffline = 2,    // 离线模式（不自动联网）
};

struct Note4Config {
    static constexpr const char* kDefaultLocationName = "广州越秀";
    static constexpr double kDefaultLatitude = 23.1291;
    static constexpr double kDefaultLongitude = 113.2644;
    static constexpr uint16_t kDefaultRefreshIntervalMin = 30;
    static constexpr uint8_t kDefaultPageIndex = 0;

    // Network & location
    char wifi_ssid[33] = {};
    char wifi_password[65] = {};
    char location_name[48] = {};
    double latitude = kDefaultLatitude;
    double longitude = kDefaultLongitude;

    // QWeather (和风天气) JWT authentication credentials.
    // Weather sync remains inactive until activated via CLI with private key.
    char qweather_api_host[96] = {};      // 专属 API Host (e.g. xxxx.re.qweatherapi.com)
    char qweather_developer_id[48] = {};  // 开发者 ID (JWT payload `iss`)
    char qweather_project_id[48] = {};    // 项目 ID (JWT payload `sub`)
    char qweather_key_id[48] = {};        // 凭据 ID (JWT header `kid`)
    char qweather_private_key[65] = {};   // 32-byte Ed25519 seed as 64-char hex

    bool IsWeatherActivated() const {
        return qweather_api_host[0] != '\0' &&
               qweather_developer_id[0] != '\0' &&
               qweather_project_id[0] != '\0' &&
               qweather_key_id[0] != '\0' &&
               qweather_private_key[0] != '\0';
    }

    // 1. 声音提醒 (Sound & Alerts)
    uint8_t volume = 70;            // 0..100 (step 10)
    bool hourly_chime = true;       // 准时播报

    // 2. 页面显示 (Display & Pages)
    bool global_bold = false;       // 全局粗体
    uint8_t default_page = kDefaultPageIndex;   // 默认主页
    bool show_lunar = true;         // 显示农历
    uint32_t visible_pages_mask = 0xFFU;  // 可见页面位掩码 (bit i = 桌面 i+1)
    uint16_t switch_interval_min = 0;    // 切换间隔 (0=关闭, 5/15/30/60 分钟)

    // 3. 时间天气 (Time & Weather)
    bool use_24h = true;            // true=24小时制, false=12小时制

    // 4. 网络同步 (Network & Sync)
    bool standby_network = false;   // 待机联网
    Note4WifiMode wifi_mode = Note4WifiMode::kOnDemand;  // Wi-Fi 模式
    uint16_t refresh_interval_min = kDefaultRefreshIntervalMin;  // 同步周期(分钟)

    // 5. 系统维护 (System Maintenance)
    bool led_enabled = true;        // LED 指示灯总开关（开启后充电等模块方可点亮）
    bool log_enabled = true;        // 日志采集
};

class Note4ConfigStore {
public:
    esp_err_t Init();
    esp_err_t Load(Note4Config* out_config) const;
    esp_err_t Save(const Note4Config& config) const;
    esp_err_t ResetFactory() const;
    static void FillDefaults(Note4Config* config);

private:
    bool initialized_ = false;
};

#endif  // NOTE4_CONFIG_H_
