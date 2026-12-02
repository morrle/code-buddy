#include "note4_wifi.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"

namespace {

constexpr char kTag[] = "note4_wifi";
constexpr EventBits_t kConnectedBit = BIT0;
constexpr EventBits_t kHardFailBit = BIT1;

const char* AuthModeToStr(wifi_auth_mode_t mode) {
    switch (mode) {
        case WIFI_AUTH_OPEN:
            return "OPEN";
        case WIFI_AUTH_WEP:
            return "WEP";
        case WIFI_AUTH_WPA_PSK:
            return "WPA_PSK";
        case WIFI_AUTH_WPA2_PSK:
            return "WPA2_PSK";
        case WIFI_AUTH_WPA_WPA2_PSK:
            return "WPA_WPA2_PSK";
        case WIFI_AUTH_ENTERPRISE:
            return "WPA2_ENTERPRISE";
        case WIFI_AUTH_WPA3_PSK:
            return "WPA3_PSK";
        case WIFI_AUTH_WPA2_WPA3_PSK:
            return "WPA2_WPA3_PSK";
        case WIFI_AUTH_WAPI_PSK:
            return "WAPI_PSK";
        case WIFI_AUTH_OWE:
            return "OWE";
        default:
            return "UNKNOWN";
    }
}

bool IsHardDisconnectReason(uint8_t reason) {
    return reason == WIFI_REASON_NO_AP_FOUND ||
           reason == WIFI_REASON_AUTH_FAIL ||
           reason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT ||
           reason == WIFI_REASON_HANDSHAKE_TIMEOUT ||
           reason == WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD ||
           reason == WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD;
}

}  // namespace

Note4WifiManager::~Note4WifiManager() {
    Disconnect();
    if (wifi_handler_ != nullptr) {
        esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                              wifi_handler_);
        wifi_handler_ = nullptr;
    }
    if (ip_handler_ != nullptr) {
        esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                              ip_handler_);
        ip_handler_ = nullptr;
    }
    if (event_group_ != nullptr) {
        vEventGroupDelete(event_group_);
        event_group_ = nullptr;
    }
}

esp_err_t Note4WifiManager::Init() {
    if (initialized_) {
        return ESP_OK;
    }

    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    if (netif_ == nullptr) {
        netif_ = esp_netif_create_default_wifi_sta();
        if (netif_ == nullptr) {
            return ESP_ERR_NO_MEM;
        }
    }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "esp_wifi_init failed: %s", esp_err_to_name(err));
        return err;
    }

    event_group_ = xEventGroupCreate();
    if (event_group_ == nullptr) {
        esp_wifi_deinit();
        return ESP_ERR_NO_MEM;
    }

    auto cleanup_on_error = [&]() {
        if (ip_handler_ != nullptr) {
            esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                  ip_handler_);
            ip_handler_ = nullptr;
        }
        if (wifi_handler_ != nullptr) {
            esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                  wifi_handler_);
            wifi_handler_ = nullptr;
        }
        if (event_group_ != nullptr) {
            vEventGroupDelete(event_group_);
            event_group_ = nullptr;
        }
        esp_wifi_deinit();
    };

    err = esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &Note4WifiManager::EventHandler, this,
        &wifi_handler_);
    if (err != ESP_OK) {
        cleanup_on_error();
        return err;
    }

    err = esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &Note4WifiManager::EventHandler, this,
        &ip_handler_);
    if (err != ESP_OK) {
        cleanup_on_error();
        return err;
    }

    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) {
        cleanup_on_error();
        return err;
    }

    initialized_ = true;
    return ESP_OK;
}

void Note4WifiManager::EventHandler(void* arg, esp_event_base_t base,
                                    int32_t event_id, void* event_data) {
    static_cast<Note4WifiManager*>(arg)->HandleEvent(base, event_id,
                                                     event_data);
}

void Note4WifiManager::HandleEvent(esp_event_base_t base, int32_t event_id,
                                   void* event_data) {
    if (base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        if (!scan_only_start_.load(std::memory_order_acquire)) {
            esp_wifi_connect();
        }
    } else if (base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        auto* disc = static_cast<wifi_event_sta_disconnected_t*>(event_data);
        const uint8_t reason = disc != nullptr ? disc->reason : 0;
        last_disconnect_reason_.store(reason, std::memory_order_release);
        const bool was_connected =
            connected_.exchange(false, std::memory_order_acq_rel);
        const bool intentional =
            intentional_disconnect_.load(std::memory_order_acquire);
        ESP_LOGW(kTag, "Wi-Fi disconnected (reason=%u, intentional=%d)",
                 static_cast<unsigned>(reason), intentional ? 1 : 0);

        if (connecting_.load(std::memory_order_acquire)) {
            if (IsHardDisconnectReason(reason)) {
                connecting_.store(false, std::memory_order_release);
                xEventGroupSetBits(event_group_, kHardFailBit);
            } else if (!intentional) {
                // Transient drop while connecting: retry inside current timeout window.
                esp_wifi_connect();
            }
        } else if (was_connected && !intentional) {
            std::function<void()> cb;
            {
                std::lock_guard<std::mutex> lock(cb_mutex_);
                cb = on_disconnected_;
            }
            if (cb) {
                cb();
            }
        }
    } else if (base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        auto* event = static_cast<ip_event_got_ip_t*>(event_data);
        ESP_LOGI(kTag, "got IP: " IPSTR, IP2STR(&event->ip_info.ip));
        last_disconnect_reason_.store(0, std::memory_order_release);
        connecting_.store(false, std::memory_order_release);
        connected_.store(true, std::memory_order_release);
        xEventGroupSetBits(event_group_, kConnectedBit);
        std::function<void(uint32_t)> cb;
        {
            std::lock_guard<std::mutex> lock(cb_mutex_);
            cb = on_connected_;
        }
        if (cb) {
            cb(event->ip_info.ip.addr);
        }
    }
}

Note4WifiConnectResult Note4WifiManager::Connect(const char* ssid,
                                                 const char* password,
                                                 uint32_t timeout_ms) {
    std::lock_guard<std::mutex> op_lock(op_mutex_);
    last_err_.store(ESP_OK, std::memory_order_release);
    if (ssid == nullptr || ssid[0] == '\0') {
        return Note4WifiConnectResult::kUnconfigured;
    }
    if (!initialized_) {
        esp_err_t init_err = Init();
        if (init_err != ESP_OK) {
            last_err_.store(init_err, std::memory_order_release);
            ESP_LOGE(kTag, "Wi-Fi Init failed: %s", esp_err_to_name(init_err));
            return Note4WifiConnectResult::kDisconnectedOrUnreachable;
        }
    }

    scan_only_start_.store(false, std::memory_order_release);

    if (started_) {
        // Abort any in-flight connect attempt cleanly before reconfiguring.
        intentional_disconnect_.store(true, std::memory_order_release);
        connecting_.store(false, std::memory_order_release);
        connected_.store(false, std::memory_order_release);
        esp_wifi_disconnect();
    }

    wifi_config_t wifi_cfg = {};
    std::strncpy(reinterpret_cast<char*>(wifi_cfg.sta.ssid), ssid,
                 sizeof(wifi_cfg.sta.ssid) - 1);
    if (password != nullptr) {
        std::strncpy(reinterpret_cast<char*>(wifi_cfg.sta.password), password,
                     sizeof(wifi_cfg.sta.password) - 1);
    }
    wifi_cfg.sta.threshold.authmode =
        (password != nullptr && password[0] != '\0') ? WIFI_AUTH_WPA2_PSK
                                                     : WIFI_AUTH_OPEN;
    wifi_cfg.sta.pmf_cfg.capable = true;
    wifi_cfg.sta.pmf_cfg.required = false;

    esp_err_t cfg_err = esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg);
    if (cfg_err != ESP_OK) {
        last_err_.store(cfg_err, std::memory_order_release);
        ESP_LOGE(kTag, "esp_wifi_set_config failed: %s", esp_err_to_name(cfg_err));
        return Note4WifiConnectResult::kDisconnectedOrUnreachable;
    }

    xEventGroupClearBits(event_group_, kConnectedBit | kHardFailBit);
    last_disconnect_reason_.store(0, std::memory_order_release);
    intentional_disconnect_.store(false, std::memory_order_release);
    connected_.store(false, std::memory_order_release);
    connecting_.store(true, std::memory_order_release);

    if (!started_) {
        esp_err_t start_err = esp_wifi_start();
        if (start_err != ESP_OK) {
            last_err_.store(start_err, std::memory_order_release);
            ESP_LOGE(kTag, "esp_wifi_start failed: %s", esp_err_to_name(start_err));
            connecting_.store(false, std::memory_order_release);
            return Note4WifiConnectResult::kDisconnectedOrUnreachable;
        }
        esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
        started_ = true;
    } else {
        esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
        esp_err_t conn_err = esp_wifi_connect();
        if (conn_err != ESP_OK) {
            last_err_.store(conn_err, std::memory_order_release);
            ESP_LOGE(kTag, "esp_wifi_connect failed: %s", esp_err_to_name(conn_err));
            connecting_.store(false, std::memory_order_release);
            intentional_disconnect_.store(true, std::memory_order_release);
            esp_wifi_disconnect();
            esp_wifi_stop();
            started_ = false;
            return Note4WifiConnectResult::kDisconnectedOrUnreachable;
        }
    }

    const EventBits_t bits = xEventGroupWaitBits(
        event_group_, kConnectedBit | kHardFailBit, pdFALSE, pdFALSE,
        pdMS_TO_TICKS(timeout_ms));
    connecting_.store(false, std::memory_order_release);

    if ((bits & kConnectedBit) != 0) {
        return Note4WifiConnectResult::kConnected;
    }

    // Power down Wi-Fi RF immediately on failed connect so radio is never left
    // burning power in an unassociated STA state.
    intentional_disconnect_.store(true, std::memory_order_release);
    connected_.store(false, std::memory_order_release);
    if (started_) {
        esp_wifi_disconnect();
        esp_wifi_stop();
        started_ = false;
    }

    if ((bits & kHardFailBit) != 0) {
        ESP_LOGW(kTag, "AP unreachable or auth failed (reason=%u)",
                 static_cast<unsigned>(
                     last_disconnect_reason_.load(std::memory_order_acquire)));
        return Note4WifiConnectResult::kDisconnectedOrUnreachable;
    }
    ESP_LOGW(kTag, "Wi-Fi connect timed out after %lu ms",
             static_cast<unsigned long>(timeout_ms));
    return Note4WifiConnectResult::kTimeoutPoorNetwork;
}

void Note4WifiManager::Disconnect() {
    bool was_started = false;
    {
        std::lock_guard<std::mutex> op_lock(op_mutex_);
        // Leave intentional_disconnect_ true until the next Connect() so late
        // asynchronous STA_DISCONNECTED events never trigger on_disconnected_.
        intentional_disconnect_.store(true, std::memory_order_release);
        connecting_.store(false, std::memory_order_release);
        connected_.store(false, std::memory_order_release);
        if (started_) {
            esp_wifi_disconnect();
            esp_wifi_stop();
            started_ = false;
            was_started = true;
        }
    }
    if (was_started) {
        std::function<void()> cb;
        {
            std::lock_guard<std::mutex> lock(cb_mutex_);
            cb = on_stopped_;
        }
        if (cb) {
            cb();
        }
    }
}

esp_err_t Note4WifiManager::ScanAps(std::vector<Note4WifiApRecord>* out_aps) {
    if (out_aps == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    out_aps->clear();

    std::lock_guard<std::mutex> op_lock(op_mutex_);
    if (!initialized_) {
        esp_err_t init_err = Init();
        if (init_err != ESP_OK) {
            return init_err;
        }
    }

    bool temp_started = false;
    if (!started_) {
        scan_only_start_.store(true, std::memory_order_release);
        esp_err_t err = esp_wifi_start();
        if (err != ESP_OK) {
            scan_only_start_.store(false, std::memory_order_release);
            return err;
        }
        started_ = true;
        temp_started = true;
    }

    wifi_scan_config_t scan_cfg = {};
    scan_cfg.show_hidden = false;
    scan_cfg.scan_type = WIFI_SCAN_TYPE_ACTIVE;
    esp_err_t err = esp_wifi_scan_start(&scan_cfg, true);
    if (err == ESP_OK) {
        uint16_t ap_num = 0;
        esp_wifi_scan_get_ap_num(&ap_num);
        const uint16_t max_records = std::min<uint16_t>(ap_num, 24);
        if (max_records > 0) {
            std::vector<wifi_ap_record_t> records(max_records);
            uint16_t count = max_records;
            if (esp_wifi_scan_get_ap_records(&count, records.data()) == ESP_OK) {
                out_aps->reserve(count);
                for (uint16_t i = 0; i < count; ++i) {
                    const wifi_ap_record_t& r = records[i];
                    if (r.ssid[0] == '\0') {
                        continue;
                    }
                    Note4WifiApRecord item;
                    item.ssid.assign(reinterpret_cast<const char*>(r.ssid),
                                     strnlen(reinterpret_cast<const char*>(r.ssid),
                                             sizeof(r.ssid)));
                    char bssid_buf[20] = {};
                    std::snprintf(bssid_buf, sizeof(bssid_buf),
                                  "%02X:%02X:%02X:%02X:%02X:%02X",
                                  r.bssid[0], r.bssid[1], r.bssid[2],
                                  r.bssid[3], r.bssid[4], r.bssid[5]);
                    item.bssid = bssid_buf;
                    item.rssi = r.rssi;
                    item.channel = r.primary;
                    item.auth_mode = AuthModeToStr(r.authmode);
                    out_aps->push_back(std::move(item));
                }
                std::sort(out_aps->begin(), out_aps->end(),
                          [](const Note4WifiApRecord& a, const Note4WifiApRecord& b) {
                              return a.rssi > b.rssi;
                          });
            }
        }
    }

    if (temp_started) {
        esp_wifi_stop();
        started_ = false;
        scan_only_start_.store(false, std::memory_order_release);
    }
    return err;
}

Note4WifiLiveInfo Note4WifiManager::GetLiveInfo() const {
    Note4WifiLiveInfo info;
    info.connected = connected_.load(std::memory_order_acquire);
    if (!info.connected) {
        return info;
    }

    if (netif_ != nullptr) {
        esp_netif_ip_info_t ip_info = {};
        if (esp_netif_get_ip_info(netif_, &ip_info) == ESP_OK &&
            ip_info.ip.addr != 0) {
            char ip_buf[20] = {};
            std::snprintf(ip_buf, sizeof(ip_buf), IPSTR, IP2STR(&ip_info.ip));
            info.ip = ip_buf;
            info.ipv4_addr = ip_info.ip.addr;
        }
    }

    wifi_ap_record_t ap = {};
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        info.ssid.assign(reinterpret_cast<const char*>(ap.ssid),
                         strnlen(reinterpret_cast<const char*>(ap.ssid),
                                 sizeof(ap.ssid)));
        info.rssi = ap.rssi;
        info.channel = ap.primary;
    }
    return info;
}

WifiIconState Note4WifiManager::GetIconState() const {
    if (connecting_.load(std::memory_order_acquire)) {
        return WifiIconState::kConnecting;
    }
    if (!connected_.load(std::memory_order_acquire)) {
        return WifiIconState::kOff;
    }
    wifi_ap_record_t ap = {};
    if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK) {
        return WifiIconState::kSignalMedium;
    }
    if (ap.rssi >= -60) {
        return WifiIconState::kSignalStrong;
    }
    if (ap.rssi >= -72) {
        return WifiIconState::kSignalMedium;
    }
    return WifiIconState::kSignalWeak;
}
