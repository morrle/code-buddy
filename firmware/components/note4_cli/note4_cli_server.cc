#include "note4_cli_server.h"

#include <cstdio>

#include "esp_log.h"
#include "esp_mac.h"
#include "note4_cli_ble.h"
#include "note4_cli_http.h"
#include "note4_cli_log_hub.h"
#include "note4_cli_mdns.h"
#include "note4_cli_rpc.h"
#include "note4_cli_usb.h"

namespace {

constexpr char kTag[] = "note4_cli";

}  // namespace

Note4CliServer::Note4CliServer(Note4CliHostCallbacks host)
    : host_(std::move(host)) {
    uint8_t mac[6] = {};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    char mac_buf[20] = {};
    std::snprintf(mac_buf, sizeof(mac_buf), "%02X:%02X:%02X:%02X:%02X:%02X",
                  mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    mac_sta_str_ = mac_buf;

    char inst_buf[32] = {};
    std::snprintf(inst_buf, sizeof(inst_buf), "code-buddy-%02X%02X", mac[4],
                  mac[5]);
    device_instance_name_ = inst_buf;
}

Note4CliServer::~Note4CliServer() { Stop(); }

esp_err_t Note4CliServer::Start(uint16_t http_port) {
    http_port_ = http_port;

    log_hub_ = std::make_unique<Note4CliLogHub>();
    esp_err_t err = log_hub_->Start();
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "log hub start failed: %s", esp_err_to_name(err));
    }

    rpc_ = std::make_unique<Note4CliRpc>(host_);
    rpc_->SetBleStatusCallback([this]() {
        Note4CliBleStatus st;
        if (ble_ != nullptr) {
            st.enabled = ble_->IsEnabled();
            st.connected = ble_->IsConnected();
            st.name = ble_->DeviceName();
        }
        return st;
    });
    rpc_->SetLogSubscribeCallback([this](bool enabled, size_t tail) {
        if (ble_ != nullptr) {
            ble_->SetLogSubscription(enabled, tail);
        }
    });

    // 1. USB @CB1: serial RPC server (always active when plugged in).
    usb_ = std::make_unique<Note4CliUsb>(rpc_.get(), log_hub_.get());
    err = usb_->Start();
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "USB RPC start failed: %s", esp_err_to_name(err));
    }

    // 2. Wi-Fi HTTP/WS + mDNS objects (started automatically once Wi-Fi gets an IP).
    http_ = std::make_unique<Note4CliHttp>(rpc_.get(), log_hub_.get());
    mdns_ = std::make_unique<Note4CliMdns>();

    // 3. Bluetooth BLE GATT server (always advertising for zero-config pairing).
    ble_ = std::make_unique<Note4CliBle>(rpc_.get(), log_hub_.get());
    ble_->SetStateCallback(host_.on_ble_state_changed);
    err = ble_->Start(device_instance_name_);
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "BLE GATT start failed: %s", esp_err_to_name(err));
    }

    // If Wi-Fi was already connected before Start(), bring up HTTP + mDNS immediately.
    if (host_.wifi_manager != nullptr && host_.wifi_manager->IsConnected()) {
        const auto live = host_.wifi_manager->GetLiveInfo();
        if (live.ipv4_addr != 0) {
            OnWifiConnected(live.ipv4_addr);
        }
    }

    ESP_LOGI(kTag, "code-buddy CLI server ready (%s, HTTP :%u)",
             device_instance_name_.c_str(), static_cast<unsigned>(http_port_));
    return ESP_OK;
}

void Note4CliServer::Stop() {
    if (mdns_ != nullptr) {
        mdns_->Stop();
    }
    if (http_ != nullptr) {
        http_->Stop();
    }
    if (ble_ != nullptr) {
        ble_->Stop();
    }
    if (usb_ != nullptr) {
        usb_->Stop();
    }
    if (log_hub_ != nullptr) {
        log_hub_->Stop();
    }
}

void Note4CliServer::OnWifiConnected(uint32_t ipv4_addr) {
    if (http_ != nullptr && !http_->IsRunning()) {
        http_->Start(http_port_);
    }
    if (mdns_ != nullptr && ipv4_addr != 0) {
        const std::string fw_ver = host_.firmware_version.empty()
                                       ? std::string(kNote4FirmwareVersion)
                                       : host_.firmware_version;
        mdns_->Start(device_instance_name_, device_instance_name_, http_port_,
                     ipv4_addr, fw_ver, mac_sta_str_);
    }
}

void Note4CliServer::OnWifiDisconnected() {
    if (mdns_ != nullptr) {
        mdns_->Stop();
    }
    if (http_ != nullptr && http_->IsRunning()) {
        http_->Stop();
    }
}

bool Note4CliServer::IsBleEnabled() const {
    return ble_ != nullptr && ble_->IsEnabled();
}

bool Note4CliServer::IsBleConnected() const {
    return ble_ != nullptr && ble_->IsConnected();
}

std::string Note4CliServer::BleDeviceName() const {
    return ble_ != nullptr ? ble_->DeviceName() : device_instance_name_;
}
