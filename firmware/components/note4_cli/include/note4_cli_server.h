#ifndef NOTE4_CLI_SERVER_H_
#define NOTE4_CLI_SERVER_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "esp_err.h"
#include "note4_config.h"
#include "note4_minus_one_page.h"
#include "note4_plugin_manager.h"
#include "note4_status_bar.h"
#include "note4_text_stream.h"
#include "note4_version.h"
#include "note4_wifi.h"
#include "zectrix_board.h"

struct Note4CliHardwareSnapshot {
    std::string app_name;
    std::string firmware_version;
    std::string build_time;
    std::string idf_version;
    bool rtc_ok = false;
    bool rtc_time_valid = false;
    std::string rtc_time;  // "YYYY-MM-DD HH:MM:SS"
    Note4SysMetrics metrics = {};
    ZectrixPowerSnapshot power = {};
    size_t active_desktop_slot = 1;  // 1-based; 0 indicates Minus-One screen
};

struct Note4CliRefreshResult {
    std::string status;  // "ok" | "unconfigured" | "offline_mode" | "disconnected" | "network_error"
    std::string target;  // "all" | "time" | "weather" | "plugins"
    uint64_t duration_ms = 0;
    std::vector<std::string> synced_providers;
    bool time_synced = false;
    bool has_local_time = false;
    std::string local_time;
    bool has_weather_summary = false;
    std::string weather_summary;
    bool screen_refreshed = false;
    std::string message;
};

struct Note4CliHostCallbacks {
    std::string firmware_version = kNote4FirmwareVersion;
    Note4TextStream* text_stream = nullptr;
    Note4PluginManager* plugin_manager = nullptr;
    Note4WifiManager* wifi_manager = nullptr;

    std::function<Note4CliHardwareSnapshot()> get_hardware_snapshot;
    std::function<Note4Config()> get_config;
    std::function<esp_err_t(const Note4Config&)> save_and_apply_config;
    std::function<void(bool keep_wifi_connected)> on_wifi_config_updated;
    std::function<void()> on_wifi_cleared;
    std::function<Note4CliRefreshResult(const std::string& target,
                                        bool render_screen,
                                        bool keep_wifi_connected)>
        run_network_refresh;
    std::function<void(uint32_t delay_ms)> request_reboot;
    std::function<void(uint32_t delay_ms)> request_shutdown;
    std::function<void(BleIconState state)> on_ble_state_changed;
    std::function<void()> on_cli_session_changed;
    std::function<void(size_t slot_index)> on_plugin_data_updated;
};

class Note4CliLogHub;
class Note4CliMdns;
class Note4CliRpc;
class Note4CliUsb;
class Note4CliHttp;
class Note4CliBle;

class Note4CliServer {
public:
    static constexpr uint16_t kDefaultHttpPort = 8080;

    explicit Note4CliServer(Note4CliHostCallbacks host);
    ~Note4CliServer();

    // Start log hub, USB @CB1: RPC listener, and BLE GATT server.
    // Wi-Fi HTTP/WS server & mDNS start automatically when Wi-Fi obtains an IP.
    esp_err_t Start(uint16_t http_port = kDefaultHttpPort);
    void Stop();

    // Lifecycle notifications from Note4WifiManager.
    void OnWifiConnected(uint32_t ipv4_addr);
    void OnWifiDisconnected();

    // Query BLE runtime status for system.info and top status bar.
    bool IsBleEnabled() const;
    bool IsBleConnected() const;
    std::string BleDeviceName() const;

private:
    Note4CliHostCallbacks host_;
    uint16_t http_port_ = kDefaultHttpPort;
    std::string mac_sta_str_;
    std::string device_instance_name_;  // e.g. "code-buddy-A1B2"

    std::unique_ptr<Note4CliLogHub> log_hub_;
    std::unique_ptr<Note4CliRpc> rpc_;
    std::unique_ptr<Note4CliUsb> usb_;
    std::unique_ptr<Note4CliHttp> http_;
    std::unique_ptr<Note4CliMdns> mdns_;
    std::unique_ptr<Note4CliBle> ble_;
};

#endif  // NOTE4_CLI_SERVER_H_
