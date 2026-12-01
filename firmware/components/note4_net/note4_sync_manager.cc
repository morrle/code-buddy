#include "note4_sync_manager.h"

#include <cstdio>

#include "esp_log.h"
#include "note4_wifi.h"

namespace {

constexpr char kTag[] = "note4_sync";

}  // namespace

Note4SyncManager::Note4SyncManager(Note4WifiManager* wifi) : wifi_(wifi) {}

void Note4SyncManager::RegisterProvider(Note4SyncProvider* provider) {
    if (provider != nullptr) {
        providers_.push_back(provider);
    }
}

Note4SyncReport Note4SyncManager::SyncAll(
    const Note4Config& config, bool manual_trigger,
    Note4SyncProgressCb on_progress, Note4SyncProviderFilter provider_filter,
    bool keep_wifi_connected) {
    Note4SyncReport report;

    // 1. Check Wi-Fi configuration
    if (wifi_ == nullptr || config.wifi_ssid[0] == '\0') {
        report.status = Note4SyncStatus::kUnconfigured;
        report.final_wifi_icon = WifiIconState::kOff;
        std::snprintf(report.summary, sizeof(report.summary),
                      "未配置 Wi-Fi，请先配网");
        if (on_progress) {
            on_progress(report.summary, WifiIconState::kOff);
        }
        return report;
    }

    // 2. Check offline mode
    if (config.wifi_mode == Note4WifiMode::kOffline) {
        report.status = Note4SyncStatus::kOfflineMode;
        report.final_wifi_icon = WifiIconState::kOff;
        std::snprintf(report.summary, sizeof(report.summary),
                      "当前为离线模式，无法同步");
        if (manual_trigger && on_progress) {
            on_progress(report.summary, WifiIconState::kOff);
        }
        return report;
    }

    // 3. Connect Wi-Fi (progressive 5s -> 10s -> 15s on poor network;
    //    fast-fail as disconnected if AP is not found / unreachable).
    if (!wifi_->IsConnected()) {
        Note4WifiConnectResult conn_res = Note4WifiConnectResult::kTimeoutPoorNetwork;
        for (size_t attempt = 0; attempt < kMaxAttempts; ++attempt) {
            if (on_progress) {
                char msg[80] = {};
                if (attempt == 0) {
                    std::snprintf(msg, sizeof(msg), "正在连接 Wi-Fi...");
                } else {
                    std::snprintf(msg, sizeof(msg),
                                  "Wi-Fi 重试 (%u/%u, %ds)...",
                                  static_cast<unsigned>(attempt + 1),
                                  static_cast<unsigned>(kMaxAttempts),
                                  kRetryTimeoutsMs[attempt] / 1000);
                }
                on_progress(msg, WifiIconState::kConnecting);
            }

            conn_res = wifi_->Connect(config.wifi_ssid, config.wifi_password,
                                      static_cast<uint32_t>(kRetryTimeoutsMs[attempt]));
            if (conn_res == Note4WifiConnectResult::kConnected) {
                break;
            }
            if (conn_res == Note4WifiConnectResult::kDisconnectedOrUnreachable) {
                // AP unreachable / Wi-Fi down: stop retrying immediately.
                break;
            }
        }

        if (conn_res != Note4WifiConnectResult::kConnected) {
            wifi_->Disconnect();
            report.final_wifi_icon = WifiIconState::kOff;
            if (conn_res == Note4WifiConnectResult::kDisconnectedOrUnreachable) {
                report.status = Note4SyncStatus::kDisconnected;
                std::snprintf(report.summary, sizeof(report.summary),
                              "Wi-Fi 已断开，无法同步");
            } else {
                report.status = Note4SyncStatus::kNetworkError;
                std::snprintf(report.summary, sizeof(report.summary),
                              "网络异常：连接重试 3 次失败");
            }
            if (on_progress) {
                on_progress(report.summary, WifiIconState::kOff);
            }
            return report;
        }
    }

    report.wifi_connected = true;
    report.final_wifi_icon = wifi_->GetIconState();

    // 4. Run all registered Note4SyncProviders (Time, Weather, Quote, future desktops)
    //    with unified 3-attempt progressive retry: 5s -> 10s -> 15s (30s total).
    bool dropped_mid_sync = false;
    for (Note4SyncProvider* provider : providers_) {
        if (provider == nullptr || !provider->ShouldSync(config)) {
            continue;
        }
        if (provider_filter && !provider_filter(*provider)) {
            continue;
        }
        ++report.providers_total;

        esp_err_t last_err = ESP_FAIL;
        for (size_t attempt = 0; attempt < kMaxAttempts; ++attempt) {
            if (!wifi_->IsConnected()) {
                dropped_mid_sync = true;
                break;
            }
            if (on_progress) {
                char msg[80] = {};
                if (attempt == 0) {
                    std::snprintf(msg, sizeof(msg), "正在同步%s...",
                                  provider->display_name());
                } else {
                    std::snprintf(msg, sizeof(msg), "%s重试 (%u/%u)...",
                                  provider->display_name(),
                                  static_cast<unsigned>(attempt + 1),
                                  static_cast<unsigned>(kMaxAttempts));
                }
                on_progress(msg, wifi_->GetIconState());
            }

            last_err = provider->Sync(config, kRetryTimeoutsMs[attempt]);
            if (last_err == ESP_OK) {
                break;
            }
            ESP_LOGW(kTag, "provider '%s' attempt %u/%u failed (%s, budget=%dms)",
                     provider->id(), static_cast<unsigned>(attempt + 1),
                     static_cast<unsigned>(kMaxAttempts),
                     esp_err_to_name(last_err), kRetryTimeoutsMs[attempt]);
        }

        if (dropped_mid_sync) {
            break;
        }
        if (last_err == ESP_OK) {
            ++report.providers_succeeded;
            if (provider->id() != nullptr) {
                report.synced_provider_ids.emplace_back(provider->id());
            }
            ESP_LOGI(kTag, "provider '%s' synced cleanly", provider->id());
        } else {
            ESP_LOGE(kTag, "provider '%s' failed after %u retries",
                     provider->id(), static_cast<unsigned>(kMaxAttempts));
        }
    }

    // 5. Capture signal strength before power-saving disconnect
    report.final_wifi_icon = wifi_->GetIconState();
    if (!keep_wifi_connected &&
        config.wifi_mode != Note4WifiMode::kAlwaysOn &&
        !config.standby_network) {
        wifi_->Disconnect();
    }

    if (dropped_mid_sync) {
        report.status = Note4SyncStatus::kDisconnected;
        report.final_wifi_icon = WifiIconState::kOff;
        std::snprintf(report.summary, sizeof(report.summary),
                      "Wi-Fi 已断开，同步中断");
    } else if (report.providers_total > 0 &&
               report.providers_succeeded < report.providers_total) {
        report.status = Note4SyncStatus::kNetworkError;
        std::snprintf(report.summary, sizeof(report.summary),
                      "网络异常：部分同步失败 (%u/%u)",
                      static_cast<unsigned>(report.providers_succeeded),
                      static_cast<unsigned>(report.providers_total));
    } else {
        report.status = Note4SyncStatus::kOk;
        std::snprintf(report.summary, sizeof(report.summary),
                      "同步完成 (%u/%u)",
                      static_cast<unsigned>(report.providers_succeeded),
                      static_cast<unsigned>(report.providers_total));
    }

    if (on_progress) {
        on_progress(report.summary, report.final_wifi_icon);
    }
    return report;
}
