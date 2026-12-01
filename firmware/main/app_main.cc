#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>

#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "note4_builtin_sync.h"
#include "note4_chime.h"
#include "note4_config.h"
#include "note4_minus_one_page.h"
#include "note4_page_manager.h"
#include "note4_plugin_manager.h"
#include "note4_settings_ui.h"
#include "note4_status_bar.h"
#include "note4_sync_manager.h"
#include "note4_sys_metrics.h"
#include "note4_text_stream.h"
#include "note4_time_sync.h"
#include "note4_wifi.h"
#include "zectrix_board.h"
#include "zectrix_epd.h"

namespace {

constexpr char kTag[] = "note4_app";
constexpr char kFirmwareVersion[] = "v0.5.0";
constexpr TickType_t kNormalPollTicks = pdMS_TO_TICKS(5000);
constexpr TickType_t kMinusOnePollTicks = pdMS_TO_TICKS(500);
constexpr int64_t kMinusOneMonitorIntervalUs = 5LL * 1000000LL;  // 5 seconds
constexpr int64_t kStreamMinRefreshIntervalUs = 500000LL;        // 500ms coalescing

Note4TextStream& GlobalTextStream() {
    static Note4TextStream stream;
    return stream;
}

Note4PluginManager& GlobalPluginManager() {
    static Note4PluginManager mgr("/storage");
    return mgr;
}

class Note4App {
public:
    Note4App()
        : sync_manager_(&wifi_),
          minus_one_(&GlobalTextStream()),
          settings_ui_(&board_, nullptr) {}

    void Run() {
        note4_time::InitTimezone();

        esp_err_t err = config_store_.Init();
        if (err != ESP_OK) {
            ESP_LOGE(kTag, "config store init failed: %s", esp_err_to_name(err));
            Note4ConfigStore::FillDefaults(&config_);
        } else {
            config_store_.Load(&config_);
        }

        err = board_.Init();
        if (err != ESP_OK) {
            ESP_LOGE(kTag, "board init failed: %s", esp_err_to_name(err));
        }

        // Pause background periodic sync immediately if Wi-Fi unexpectedly drops.
        wifi_.SetDisconnectCallback([this]() {
            bg_sync_paused_.store(true, std::memory_order_release);
            wifi_dropped_event_.store(true, std::memory_order_release);
        });

        ApplyRuntimeConfig();

        zectrix_epd_config_t epd_cfg = {};
        zectrix_epd_get_default_config(&epd_cfg);
        err = zectrix_epd_new(&epd_cfg, &epd_);
        if (err != ESP_OK) {
            ESP_LOGE(kTag, "EPD init failed: %s", esp_err_to_name(err));
            return;
        }

        page_manager_.SetEpd(epd_);
        settings_ui_.SetEpd(epd_);

        // 1. Permanent system Minus-One Screen (non-replaceable by CLI desktop slots).
        page_manager_.SetMinusOnePage(&minus_one_);

        // 2. System time sync provider (always active regardless of installed plugins).
        time_sync_.SetRtc(board_.rtc());
        if (note4_time::LoadFromRtc(board_.rtc())) {
            RefreshLocalTime();
        } else {
            local_tm_.tm_year = 2026 - 1900;
            local_tm_.tm_mon = 11;
            local_tm_.tm_mday = 1;
            local_tm_.tm_hour = 9;
            local_tm_.tm_min = 48;
            local_tm_.tm_wday = 2;
        }

        // 3. Load single-file (.n4p) desktop plugins from SPIFFS `assets` partition.
        //    Desktop 1 is decoupled as a .n4p plugin and installed automatically on first boot.
        auto& plug_mgr = GlobalPluginManager();
        plug_mgr.UpdateHostContext(BuildHostContext());
        plug_mgr.SetOnChangedCallback([this]() {
            plugins_changed_event_.store(true, std::memory_order_release);
        });
        err = plug_mgr.Init();
        if (err != ESP_OK) {
            ESP_LOGE(kTag, "plugin manager init failed: %s", esp_err_to_name(err));
        }
        RebindPlugins();

        if (page_manager_.PageCount() > 0) {
            const size_t start_page = std::min<size_t>(
                config_.default_page, page_manager_.PageCount() - 1);
            page_manager_.SetActiveIndex(start_page);
        }

        // Initial render on boot.
        RenderActiveScreen(true);

        // Initial scheduled network sync if Wi-Fi configured and not offline mode.
        if (HasWifiCredentials() &&
            config_.wifi_mode != Note4WifiMode::kOffline) {
            RunSyncAll(false, nullptr);
            RenderActiveScreen(true);
        } else {
            bg_sync_paused_.store(true, std::memory_order_release);
        }

        int last_rendered_min = local_tm_.tm_min;
        int last_chimed_hour =
            (time_valid_ && local_tm_.tm_min == 0) ? local_tm_.tm_hour : -1;
        int64_t last_sync_us = esp_timer_get_time();
        int64_t last_switch_us = last_sync_us;
        int64_t last_minus_one_refresh_us = last_sync_us;
        uint32_t last_stream_rev = GlobalTextStream().Revision();
        bool last_cli_connected = GlobalTextStream().IsCliConnected();

        while (true) {
            // Hot-reload desktop slots cleanly if CLI added/replaced/removed a .n4p plugin.
            if (plugins_changed_event_.exchange(false, std::memory_order_acq_rel)) {
                RebindPlugins();
                RenderActiveScreen(true);
            }

            // Reflect unexpected Wi-Fi drop in top status bar immediately.
            if (wifi_dropped_event_.exchange(false, std::memory_order_acq_rel)) {
                wifi_icon_ = WifiIconState::kOff;
                net_alert_ = "网络断开";
                page_manager_.RefreshStatusBarPartial(BuildStatusBarState());
                ESP_LOGW(kTag, "Wi-Fi dropped: paused background periodic sync");
            }

            // Reflect CLI connection state change in top status bar immediately.
            const bool cli_now = GlobalTextStream().IsCliConnected();
            if (cli_now != last_cli_connected) {
                last_cli_connected = cli_now;
                page_manager_.RefreshStatusBarPartial(BuildStatusBarState());
            }

            const TickType_t poll_ticks =
                page_manager_.IsShowingMinusOne() ? kMinusOnePollTicks
                                                  : kNormalPollTicks;
            ZectrixButtonEvent event;
            const bool has_btn = board_.WaitButton(&event, poll_ticks);

            if (has_btn) {
                if (event.button == ZectrixButton::kDown &&
                    event.action == ZectrixButtonAction::kLongPress) {
                    Shutdown();
                }

                // Long-press OK enters official-style Settings page.
                if (event.button == ZectrixButton::kOk &&
                    event.action == ZectrixButtonAction::kLongPress) {
                    OpenSettings();
                    RefreshLocalTime();
                    if (page_manager_.IsShowingMinusOne()) {
                        minus_one_.SetMetrics(metrics_sampler_.Sample(board_));
                    }
                    RenderActiveScreen(true);
                    last_rendered_min = local_tm_.tm_min;
                    last_switch_us = esp_timer_get_time();
                    last_minus_one_refresh_us = last_switch_us;
                    continue;
                }

                if (event.action == ZectrixButtonAction::kClick) {
                    if (page_manager_.IsShowingMinusOne()) {
                        if (event.button == ZectrixButton::kDown) {
                            page_manager_.ExitMinusOne();
                            RefreshLocalTime();
                            RenderActiveScreen(true);
                            last_rendered_min = local_tm_.tm_min;
                            last_switch_us = esp_timer_get_time();
                        } else if (event.button == ZectrixButton::kOk) {
                            if (GlobalTextStream().HasActiveStream()) {
                                GlobalTextStream().Clear();
                                last_stream_rev = GlobalTextStream().Revision();
                            }
                            minus_one_.SetMetrics(
                                metrics_sampler_.Sample(board_));
                            RenderActiveScreen(true);
                            last_minus_one_refresh_us = esp_timer_get_time();
                        }
                    } else {
                        if (event.button == ZectrixButton::kOk) {
                            ESP_LOGI(kTag, "OK pressed: manual sync & refresh");
                            if (HasWifiCredentials() &&
                                config_.wifi_mode != Note4WifiMode::kOffline) {
                                RunSyncAll(true, nullptr);
                                last_sync_us = esp_timer_get_time();
                            }
                            RefreshLocalTime();
                            RenderActiveScreen(true);
                            last_rendered_min = local_tm_.tm_min;
                        } else if (event.button == ZectrixButton::kUp) {
                            // On Desktop 1 (slot 0), UP enters permanent Minus-One Screen.
                            if (page_manager_.ActiveIndex() == 0 &&
                                page_manager_.ShowMinusOne()) {
                                minus_one_.SetMetrics(
                                    metrics_sampler_.Sample(board_));
                                last_stream_rev = GlobalTextStream().Revision();
                                RenderActiveScreen(true);
                                last_minus_one_refresh_us = esp_timer_get_time();
                            } else if (CycleVisiblePage(-1)) {
                                RenderActiveScreen(true);
                                last_switch_us = esp_timer_get_time();
                            }
                        } else if (event.button == ZectrixButton::kDown) {
                            if (CycleVisiblePage(1)) {
                                RenderActiveScreen(true);
                                last_switch_us = esp_timer_get_time();
                            }
                        }
                    }
                }
                continue;
            }

            const int64_t now_us = esp_timer_get_time();

            // Active-only Minus-One Screen updates (ZERO polling/refresh on other pages).
            if (page_manager_.IsShowingMinusOne()) {
                if (GlobalTextStream().HasActiveStream()) {
                    const uint32_t rev = GlobalTextStream().Revision();
                    if (rev != last_stream_rev &&
                        (now_us - last_minus_one_refresh_us) >=
                            kStreamMinRefreshIntervalUs) {
                        last_stream_rev = rev;
                        last_minus_one_refresh_us = now_us;
                        RenderActiveScreen(false);
                    }
                } else if ((now_us - last_minus_one_refresh_us) >=
                           kMinusOneMonitorIntervalUs) {
                    last_minus_one_refresh_us = now_us;
                    minus_one_.SetMetrics(metrics_sampler_.Sample(board_));
                    RenderActiveScreen(false);
                }
            }

            // Scheduled periodic network sync (skipped when Wi-Fi unconfigured,
            // offline mode, or disconnected).
            const int64_t sync_interval_us =
                static_cast<int64_t>(
                    std::max<uint16_t>(5, config_.refresh_interval_min)) *
                60LL * 1000000LL;
            if (HasWifiCredentials() &&
                config_.wifi_mode != Note4WifiMode::kOffline &&
                !bg_sync_paused_.load(std::memory_order_acquire) &&
                (now_us - last_sync_us) >= sync_interval_us) {
                RunSyncAll(false, nullptr);
                last_sync_us = esp_timer_get_time();
                RefreshLocalTime();
                if (!page_manager_.IsShowingMinusOne()) {
                    RenderActiveScreen(true);
                }
                last_rendered_min = local_tm_.tm_min;
                continue;
            }

            // Automatic desktop page rotation (only when on desktop pages).
            if (!page_manager_.IsShowingMinusOne() &&
                config_.switch_interval_min > 0) {
                const int64_t sw_us =
                    static_cast<int64_t>(config_.switch_interval_min) * 60LL *
                    1000000LL;
                if ((now_us - last_switch_us) >= sw_us) {
                    last_switch_us = now_us;
                    if (CycleVisiblePage(1)) {
                        RenderActiveScreen(true);
                    }
                }
            }

            // Minute rollover update + hourly voice chime ("现在是十二点整").
            RefreshLocalTime();
            if (time_valid_ && local_tm_.tm_min != last_rendered_min) {
                last_rendered_min = local_tm_.tm_min;
                if (!page_manager_.IsShowingMinusOne()) {
                    RenderActiveScreen(true);
                }

                if (config_.hourly_chime && local_tm_.tm_min == 0 &&
                    local_tm_.tm_hour != last_chimed_hour) {
                    last_chimed_hour = local_tm_.tm_hour;
                    note4_audio::SpeakHour(board_, local_tm_.tm_hour,
                                           config_.use_24h, config_.volume);
                }
            }
        }
    }

private:
    bool HasWifiCredentials() const { return config_.wifi_ssid[0] != '\0'; }

    void RebindPlugins() {
        GlobalPluginManager().BindToManagers(page_manager_, sync_manager_,
                                             {&time_sync_});
    }

    Note4PluginHostContext BuildHostContext() {
        Note4PluginHostContext ctx;
        ctx.local_tm = local_tm_;
        ctx.time_valid = time_valid_;
        ctx.config = config_;
        ctx.power = board_.ReadPowerSnapshot();
        return ctx;
    }

    void ApplyRuntimeConfig() {
        board_.SetPowerLed(config_.led_enabled);
        esp_log_level_set("*", config_.log_enabled ? ESP_LOG_INFO : ESP_LOG_ERROR);
        page_manager_.SetGlobalBold(config_.global_bold);

        if (config_.wifi_mode == Note4WifiMode::kOffline || !HasWifiCredentials()) {
            wifi_.Disconnect();
            wifi_icon_ = WifiIconState::kOff;
            bg_sync_paused_.store(true, std::memory_order_release);
            if (config_.wifi_mode == Note4WifiMode::kOffline) {
                net_alert_ = nullptr;
            }
        }
    }

    void RefreshLocalTime() {
        std::tm tm_now = {};
        if (note4_time::GetLocalTime(&tm_now)) {
            local_tm_ = tm_now;
            time_valid_ = true;
        }
    }

    bool CycleVisiblePage(int delta) {
        const size_t n = page_manager_.PageCount();
        if (n <= 1) {
            return false;
        }
        const size_t cur = page_manager_.ActiveIndex();
        for (size_t step = 1; step < n; ++step) {
            const size_t candidate =
                (cur + n + static_cast<size_t>(delta * static_cast<int>(step))) % n;
            if ((config_.visible_pages_mask & (1U << candidate)) != 0) {
                page_manager_.SetActiveIndex(candidate);
                return true;
            }
        }
        return false;
    }

    void RunSyncAll(bool manual_trigger,
                    std::function<void(const char*)> ui_progress) {
        net_alert_ = nullptr;

        const Note4SyncReport report = sync_manager_.SyncAll(
            config_, manual_trigger,
            [&](const char* msg, WifiIconState icon) {
                wifi_icon_ = icon;
                if (ui_progress) {
                    ui_progress(msg);
                } else {
                    page_manager_.RefreshStatusBarPartial(BuildStatusBarState());
                }
            });

        wifi_icon_ = report.final_wifi_icon;

        switch (report.status) {
            case Note4SyncStatus::kOk:
                net_alert_ = nullptr;
                bg_sync_paused_.store(false, std::memory_order_release);
                RefreshLocalTime();
                break;
            case Note4SyncStatus::kDisconnected:
                net_alert_ = "网络断开";
                bg_sync_paused_.store(true, std::memory_order_release);
                break;
            case Note4SyncStatus::kNetworkError:
                net_alert_ = "网络异常";
                RefreshLocalTime();
                break;
            case Note4SyncStatus::kUnconfigured:
            case Note4SyncStatus::kOfflineMode:
                net_alert_ = nullptr;
                bg_sync_paused_.store(true, std::memory_order_release);
                break;
        }
    }

    StatusBarState BuildStatusBarState() {
        const ZectrixPowerSnapshot power = board_.ReadPowerSnapshot();
        StatusBarState status;
        status.wifi = wifi_icon_;
        status.ble = ble_icon_;
        status.show_ble_when_off = true;
        status.cli_connected = GlobalTextStream().IsCliConnected();
        status.net_alert = net_alert_;
        status.ApplyPowerSnapshot(power);
        return status;
    }

    void RenderActiveScreen(bool full_refresh) {
        if (!page_manager_.IsShowingMinusOne()) {
            GlobalPluginManager().UpdateHostContext(BuildHostContext());
        }

        page_manager_.SetGlobalBold(config_.global_bold);
        const StatusBarState status = BuildStatusBarState();
        const esp_err_t err =
            full_refresh ? page_manager_.RenderFull(status)
                         : page_manager_.RenderPartial(status);
        if (err != ESP_OK) {
            ESP_LOGE(kTag, "EPD refresh failed: %s", esp_err_to_name(err));
        }
    }

    Note4DeviceAboutInfo CollectAboutInfo() const {
        Note4DeviceAboutInfo info;
        info.app_name = "Zectrix NOTE4 Dashboard";
        info.firmware_version = kFirmwareVersion;
        info.build_time = __DATE__ " " __TIME__;
        info.idf_version = esp_get_idf_version();
        info.rtc_ok = (board_.rtc() != nullptr);

        uint8_t mac[6] = {};
        esp_read_mac(mac, ESP_MAC_WIFI_STA);
        std::snprintf(info.wifi_mac, sizeof(info.wifi_mac),
                      "%02X:%02X:%02X:%02X:%02X:%02X",
                      mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

        uint32_t flash_bytes = 0;
        esp_flash_get_size(nullptr, &flash_bytes);
        info.flash_mb = flash_bytes / (1024 * 1024);

        const size_t psram_bytes = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
        info.psram_mb = static_cast<uint32_t>(psram_bytes / (1024 * 1024));
        return info;
    }

    void OpenSettings() {
        Note4SettingsCallbacks cb;
        cb.get_status_bar = [this]() { return BuildStatusBarState(); };
        cb.on_config_changed = [this](const Note4Config& cfg) {
            config_store_.Save(cfg);
            if (cfg.wifi_mode != Note4WifiMode::kOffline && HasWifiCredentials()) {
                bg_sync_paused_.store(false, std::memory_order_release);
            }
            ApplyRuntimeConfig();
        };
        cb.on_volume_preview = [this](uint8_t vol) {
            note4_audio::PlayBeep(board_, vol);
        };
        cb.on_chime_test = [this](uint8_t vol, bool use_24h) {
            RefreshLocalTime();
            const int hr = time_valid_ ? local_tm_.tm_hour : 12;
            note4_audio::SpeakHour(board_, hr, use_24h, vol);
        };
        cb.on_sync_now = [this](std::function<void(const char*)> on_progress) {
            RunSyncAll(true, std::move(on_progress));
        };
        cb.on_reprovision_wifi = [this]() {
            wifi_.Disconnect();
            wifi_icon_ = WifiIconState::kOff;
            net_alert_ = nullptr;
            bg_sync_paused_.store(true, std::memory_order_release);
            ble_icon_ = BleIconState::kAdvertising;
        };
        cb.on_reboot = [this]() {
            ESP_LOGI(kTag, "reboot requested from settings");
            wifi_.Disconnect();
            vTaskDelay(pdMS_TO_TICKS(100));
            esp_restart();
        };
        cb.on_shutdown = [this]() { Shutdown(); };
        cb.on_factory_reset = [this]() {
            ESP_LOGW(kTag, "factory reset requested from settings");
            wifi_.Disconnect();
            GlobalPluginManager().RestoreFactoryDesktop1();
            config_store_.ResetFactory();
            vTaskDelay(pdMS_TO_TICKS(150));
            esp_restart();
        };
        cb.get_page_count = [this]() { return page_manager_.PageCount(); };
        cb.get_page_label = [this](size_t idx) -> const char* {
            Note4Page* p = page_manager_.PageAt(idx);
            return (p != nullptr && p->status_label() != nullptr)
                       ? p->status_label()
                       : "桌面";
        };
        cb.get_about_info = [this]() { return CollectAboutInfo(); };
        cb.get_power_snapshot = [this]() { return board_.ReadPowerSnapshot(); };

        settings_ui_.Run(&config_, cb);

        if ((config_.visible_pages_mask &
             (1U << page_manager_.ActiveIndex())) == 0) {
            for (size_t i = 0; i < page_manager_.PageCount(); ++i) {
                if ((config_.visible_pages_mask & (1U << i)) != 0) {
                    page_manager_.SetActiveIndex(i);
                    break;
                }
            }
        }
    }

    [[noreturn]] void Shutdown() {
        ESP_LOGI(kTag, "shutting down: clearing display and cutting battery latch");
        wifi_.Disconnect();
        page_manager_.ClearDisplay();
        board_.SetPowerLed(false);
        board_.SetAuxI2cPower(false);
        vTaskDelay(pdMS_TO_TICKS(100));
        board_.CutBatteryPower();
        vTaskDelay(pdMS_TO_TICKS(100));
        esp_deep_sleep_start();
    }

    Note4ConfigStore config_store_;
    Note4Config config_;
    ZectrixBoard board_;
    Note4WifiManager wifi_;
    Note4SyncManager sync_manager_;
    Note4TimeSyncProvider time_sync_;
    zectrix_epd_handle_t epd_ = nullptr;
    Note4PageManager page_manager_;
    Note4MinusOnePage minus_one_;
    Note4SysMetricsSampler metrics_sampler_;
    Note4SettingsUi settings_ui_;
    std::tm local_tm_ = {};
    bool time_valid_ = false;
    WifiIconState wifi_icon_ = WifiIconState::kOff;
    BleIconState ble_icon_ = BleIconState::kOff;
    const char* net_alert_ = nullptr;
    std::atomic<bool> bg_sync_paused_{false};
    std::atomic<bool> wifi_dropped_event_{false};
    std::atomic<bool> plugins_changed_event_{false};
};

}  // namespace

Note4TextStream& Note4GetTextStream() { return GlobalTextStream(); }
Note4PluginManager& Note4GetPluginManager() { return GlobalPluginManager(); }

extern "C" void app_main(void) {
    static Note4App app;
    app.Run();
}
