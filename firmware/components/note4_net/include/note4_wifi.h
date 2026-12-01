#ifndef NOTE4_WIFI_H_
#define NOTE4_WIFI_H_

#include <cstdint>
#include <functional>

#include "esp_err.h"
#include "esp_event.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "note4_status_bar.h"

enum class Note4WifiConnectResult : uint8_t {
    kConnected = 0,
    kUnconfigured,
    kDisconnectedOrUnreachable,  // AP not found / auth failed / hard disconnect
    kTimeoutPoorNetwork,         // Flaky / slow link timed out
};

class Note4WifiManager {
public:
    Note4WifiManager() = default;
    ~Note4WifiManager();

    esp_err_t Init();
    Note4WifiConnectResult Connect(const char* ssid, const char* password,
                                   uint32_t timeout_ms = 5000);
    void Disconnect();

    // Invoked when an active Wi-Fi link unexpectedly disconnects.
    void SetDisconnectCallback(std::function<void()> cb) {
        on_disconnected_ = std::move(cb);
    }

    bool IsConnected() const { return connected_; }
    uint8_t LastDisconnectReason() const { return last_disconnect_reason_; }
    WifiIconState GetIconState() const;

private:
    static void EventHandler(void* arg, esp_event_base_t base,
                             int32_t event_id, void* event_data);
    void HandleEvent(esp_event_base_t base, int32_t event_id, void* event_data);

    bool initialized_ = false;
    bool started_ = false;
    bool connecting_ = false;
    bool connected_ = false;
    bool intentional_disconnect_ = false;
    uint8_t last_disconnect_reason_ = 0;
    EventGroupHandle_t event_group_ = nullptr;
    esp_event_handler_instance_t wifi_handler_ = nullptr;
    esp_event_handler_instance_t ip_handler_ = nullptr;
    std::function<void()> on_disconnected_;
};

#endif  // NOTE4_WIFI_H_
