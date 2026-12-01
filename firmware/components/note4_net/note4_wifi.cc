#include "note4_wifi.h"

#include <cstring>

#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"

namespace {

constexpr char kTag[] = "note4_wifi";
constexpr EventBits_t kConnectedBit = BIT0;
constexpr EventBits_t kHardFailBit = BIT1;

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

    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        return err;
    }

    event_group_ = xEventGroupCreate();
    if (event_group_ == nullptr) {
        return ESP_ERR_NO_MEM;
    }

    err = esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &Note4WifiManager::EventHandler, this,
        &wifi_handler_);
    if (err != ESP_OK) {
        return err;
    }

    err = esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &Note4WifiManager::EventHandler, this,
        &ip_handler_);
    if (err != ESP_OK) {
        return err;
    }

    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) {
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
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        auto* disc = static_cast<wifi_event_sta_disconnected_t*>(event_data);
        last_disconnect_reason_ = disc != nullptr ? disc->reason : 0;
        const bool was_connected = connected_;
        connected_ = false;
        ESP_LOGW(kTag, "Wi-Fi disconnected (reason=%u, intentional=%d)",
                 static_cast<unsigned>(last_disconnect_reason_),
                 intentional_disconnect_ ? 1 : 0);

        if (connecting_) {
            if (IsHardDisconnectReason(last_disconnect_reason_)) {
                connecting_ = false;
                xEventGroupSetBits(event_group_, kHardFailBit);
            } else {
                // Transient drop while connecting: retry inside current timeout window.
                esp_wifi_connect();
            }
        } else if (was_connected && !intentional_disconnect_ &&
                   on_disconnected_) {
            on_disconnected_();
        }
    } else if (base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        auto* event = static_cast<ip_event_got_ip_t*>(event_data);
        ESP_LOGI(kTag, "got IP: " IPSTR, IP2STR(&event->ip_info.ip));
        last_disconnect_reason_ = 0;
        connecting_ = false;
        connected_ = true;
        xEventGroupSetBits(event_group_, kConnectedBit);
    }
}

Note4WifiConnectResult Note4WifiManager::Connect(const char* ssid,
                                                 const char* password,
                                                 uint32_t timeout_ms) {
    if (ssid == nullptr || ssid[0] == '\0') {
        return Note4WifiConnectResult::kUnconfigured;
    }
    if (!initialized_) {
        if (Init() != ESP_OK) {
            return Note4WifiConnectResult::kDisconnectedOrUnreachable;
        }
    }

    wifi_config_t wifi_cfg = {};
    std::strncpy(reinterpret_cast<char*>(wifi_cfg.sta.ssid), ssid,
                 sizeof(wifi_cfg.sta.ssid) - 1);
    if (password != nullptr) {
        std::strncpy(reinterpret_cast<char*>(wifi_cfg.sta.password), password,
                     sizeof(wifi_cfg.sta.password) - 1);
    }
    wifi_cfg.sta.threshold.authmode =
        (password != nullptr && password[0] != '\0') ? WIFI_AUTH_WPA_WPA2_PSK
                                                     : WIFI_AUTH_OPEN;

    if (esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg) != ESP_OK) {
        return Note4WifiConnectResult::kDisconnectedOrUnreachable;
    }

    xEventGroupClearBits(event_group_, kConnectedBit | kHardFailBit);
    last_disconnect_reason_ = 0;
    intentional_disconnect_ = false;
    connected_ = false;
    connecting_ = true;

    if (!started_) {
        if (esp_wifi_start() != ESP_OK) {
            connecting_ = false;
            return Note4WifiConnectResult::kDisconnectedOrUnreachable;
        }
        started_ = true;
    } else {
        esp_wifi_connect();
    }

    const EventBits_t bits = xEventGroupWaitBits(
        event_group_, kConnectedBit | kHardFailBit, pdFALSE, pdFALSE,
        pdMS_TO_TICKS(timeout_ms));
    connecting_ = false;

    if ((bits & kConnectedBit) != 0) {
        return Note4WifiConnectResult::kConnected;
    }
    if ((bits & kHardFailBit) != 0) {
        ESP_LOGW(kTag, "AP unreachable or auth failed (reason=%u)",
                 static_cast<unsigned>(last_disconnect_reason_));
        return Note4WifiConnectResult::kDisconnectedOrUnreachable;
    }
    ESP_LOGW(kTag, "Wi-Fi connect timed out after %lu ms",
             static_cast<unsigned long>(timeout_ms));
    return Note4WifiConnectResult::kTimeoutPoorNetwork;
}

void Note4WifiManager::Disconnect() {
    intentional_disconnect_ = true;
    connecting_ = false;
    connected_ = false;
    if (started_) {
        esp_wifi_disconnect();
        esp_wifi_stop();
        started_ = false;
    }
    intentional_disconnect_ = false;
}

WifiIconState Note4WifiManager::GetIconState() const {
    if (connecting_) {
        return WifiIconState::kConnecting;
    }
    if (!connected_) {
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
