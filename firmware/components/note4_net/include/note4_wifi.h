#ifndef NOTE4_WIFI_H_
#define NOTE4_WIFI_H_

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "esp_err.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "note4_status_bar.h"

enum class Note4WifiConnectResult : uint8_t {
    kConnected = 0,
    kUnconfigured,
    kDisconnectedOrUnreachable,  // AP not found / auth failed / hard disconnect
    kTimeoutPoorNetwork,         // Flaky / slow link timed out
};

struct Note4WifiLiveInfo {
    bool connected = false;
    std::string ssid;
    std::string ip;
    int8_t rssi = 0;
    uint8_t channel = 0;
    uint32_t ipv4_addr = 0;  // Network byte order (lwIP ip4_addr.addr)
};

struct Note4WifiApRecord {
    std::string ssid;
    std::string bssid;
    int8_t rssi = 0;
    uint8_t channel = 0;
    std::string auth_mode;
};

class Note4WifiManager {
public:
    Note4WifiManager() = default;
    ~Note4WifiManager();

    esp_err_t Init();
    Note4WifiConnectResult Connect(const char* ssid, const char* password,
                                   uint32_t timeout_ms = 5000);
    void Disconnect();

    // Scan nearby 2.4GHz Wi-Fi APs (works whether currently connected or idle).
    esp_err_t ScanAps(std::vector<Note4WifiApRecord>* out_aps);

    // Query live connection info (IP, SSID, RSSI, channel).
    Note4WifiLiveInfo GetLiveInfo() const;

    // Invoked when Wi-Fi obtains an IPv4 address.
    void SetConnectCallback(std::function<void(uint32_t ipv4_addr)> cb) {
        std::lock_guard<std::mutex> lock(cb_mutex_);
        on_connected_ = std::move(cb);
    }

    // Invoked when an active Wi-Fi link unexpectedly disconnects.
    void SetDisconnectCallback(std::function<void()> cb) {
        std::lock_guard<std::mutex> lock(cb_mutex_);
        on_disconnected_ = std::move(cb);
    }

    // Invoked when Wi-Fi is intentionally stopped (e.g. on-demand power save).
    void SetStopCallback(std::function<void()> cb) {
        std::lock_guard<std::mutex> lock(cb_mutex_);
        on_stopped_ = std::move(cb);
    }

    bool IsConnected() const { return connected_.load(std::memory_order_acquire); }
    uint8_t LastDisconnectReason() const {
        return last_disconnect_reason_.load(std::memory_order_acquire);
    }
    esp_err_t LastError() const {
        return static_cast<esp_err_t>(last_err_.load(std::memory_order_acquire));
    }
    WifiIconState GetIconState() const;

private:
    static void EventHandler(void* arg, esp_event_base_t base,
                             int32_t event_id, void* event_data);
    void HandleEvent(esp_event_base_t base, int32_t event_id, void* event_data);

    mutable std::mutex op_mutex_;
    mutable std::mutex cb_mutex_;
    bool initialized_ = false;
    bool started_ = false;
    std::atomic<bool> connecting_{false};
    std::atomic<bool> connected_{false};
    std::atomic<bool> intentional_disconnect_{false};
    std::atomic<bool> scan_only_start_{false};
    std::atomic<uint8_t> last_disconnect_reason_{0};
    std::atomic<int32_t> last_err_{ESP_OK};
    esp_netif_t* netif_ = nullptr;
    EventGroupHandle_t event_group_ = nullptr;
    esp_event_handler_instance_t wifi_handler_ = nullptr;
    esp_event_handler_instance_t ip_handler_ = nullptr;
    std::function<void(uint32_t ipv4_addr)> on_connected_;
    std::function<void()> on_disconnected_;
    std::function<void()> on_stopped_;
};

#endif  // NOTE4_WIFI_H_
