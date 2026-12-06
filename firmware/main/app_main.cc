#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <utility>

#include "cJSON.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_pm.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "note4_app_services.h"
#include "note4_builtin_sync.h"
#include "note4_chime.h"
#include "note4_cli_server.h"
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
#include "note4_version.h"
#include "note4_weather_client.h"
#include "note4_wifi.h"
#include "zectrix_board.h"
#include "zectrix_epd.h"

namespace {

constexpr char kTag[] = "note4_app";
constexpr int64_t kMinusOneMonitorIntervalUs = 5LL * 1000000LL;      // 5 seconds
constexpr int64_t kStreamMinRefreshIntervalUs = 500000LL;            // 500ms coalescing
constexpr int64_t kPluginPushMinRefreshIntervalUs = 800000LL;        // 800ms coalescing
constexpr int64_t kBatteryGuardIntervalUs = 60LL * 1000000LL;        // 60 seconds
constexpr uint16_t kLowBatteryShutdownMv = 3300;
constexpr int kLowBatteryConfirmSamples = 3;
constexpr int64_t kWifiReconnectBackoffSec[] = {10, 30, 60, 120, 300};

Note4TextStream& GlobalTextStream() {
    static Note4TextStream* stream = []() {
        void* mem = heap_caps_malloc_prefer(
            sizeof(Note4TextStream), 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        return new (mem) Note4TextStream();
    }();
    return *stream;
}

Note4PluginManager& GlobalPluginManager() {
    static Note4PluginManager* mgr = []() {
        void* mem = heap_caps_malloc_prefer(
            sizeof(Note4PluginManager), 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        return new (mem) Note4PluginManager("/storage");
    }();
    return *mgr;
}

const char* WmoShortLabelZh(int code) {
    if (code == 0) return "晴";
    if (code == 1 || code == 2) return "多云";
    if (code == 3) return "阴";
    if (code == 45 || code == 48) return "雾";
    if ((code >= 51 && code <= 57) || (code >= 61 && code <= 67) ||
        (code >= 80 && code <= 82)) {
        return "雨";
    }
    if ((code >= 71 && code <= 77) || code == 85 || code == 86) return "雪";
    if (code >= 95) return "雷雨";
    return "多云";
}

const char* SyncStatusToStr(Note4SyncStatus s) {
    switch (s) {
        case Note4SyncStatus::kOk:
            return "ok";
        case Note4SyncStatus::kUnconfigured:
            return "unconfigured";
        case Note4SyncStatus::kOfflineMode:
            return "offline_mode";
        case Note4SyncStatus::kDisconnected:
            return "disconnected";
        case Note4SyncStatus::kNetworkError:
            return "network_error";
    }
    return "network_error";
}

class Note4App {
public:
    Note4App()
        : sync_manager_(&wifi_),
          minus_one_(&GlobalTextStream()),
          settings_ui_(&board_, page_manager_) {}

    void Run() {
        ConfigurePowerManagement();
        note4_time::InitTimezone();
        render_done_sem_ = xSemaphoreCreateBinary();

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

        // Defer HTTP/mDNS start/stop out of the small sys_evt task onto app_main.
        wifi_.SetConnectCallback([this](uint32_t ipv4_addr) {
            wifi_icon_.store(wifi_.GetIconState(), std::memory_order_release);
            net_alert_.store(nullptr, std::memory_order_release);
            status_bar_dirty_.store(true, std::memory_order_release);
            wifi_connected_ip_.store(ipv4_addr, std::memory_order_release);
            wifi_connected_event_.store(true, std::memory_order_release);
            board_.WakeWait();
        });
        wifi_.SetDisconnectCallback([this]() {
            bg_sync_paused_.store(true, std::memory_order_release);
            wifi_dropped_event_.store(true, std::memory_order_release);
            wifi_stopped_event_.store(true, std::memory_order_release);
            board_.WakeWait();
        });
        wifi_.SetStopCallback([this]() {
            wifi_stopped_event_.store(true, std::memory_order_release);
            board_.WakeWait();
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
            board_.WakeWait();
        });
        err = plug_mgr.Init();
        if (err != ESP_OK) {
            ESP_LOGE(kTag, "plugin manager init failed: %s", esp_err_to_name(err));
        }
        RebindPlugins();

        if (page_manager_.PageCount() > 0) {
            const size_t start_page = std::min<size_t>(
                GetConfigCopy().default_page, page_manager_.PageCount() - 1);
            page_manager_.SetActiveIndex(start_page);
            EnsureActivePageVisible();
        }

        // Prime static flash/image disk info on app_main's internal stack so
        // PSRAM-stacked CLI tasks can read system.info without flash reads.
        SampleMetricsThreadSafe();

        // 4. Start code-buddy CLI server (USB @CB1:, Wi-Fi HTTP/WS + mDNS, BLE GATT).
        StartCliServer();

        // Initial render on boot.
        RenderActiveScreen(true);

        // Initial scheduled network sync if Wi-Fi configured and not offline mode.
        if (HasWifiCredentials() &&
            GetConfigCopy().wifi_mode != Note4WifiMode::kOffline) {
            RunSyncAll(false, nullptr);
            RenderActiveScreen(true);
        } else {
            bg_sync_paused_.store(true, std::memory_order_release);
        }

        int last_rendered_min = GetLocalTimeSnapshot().first.tm_min;
        int last_chimed_hour = -1;
        {
            const auto [tm_init, valid_init] = GetLocalTimeSnapshot();
            if (valid_init && tm_init.tm_min == 0) {
                last_chimed_hour = tm_init.tm_hour;
            }
        }
        int64_t last_sync_us = esp_timer_get_time();
        int64_t last_switch_us = last_sync_us;
        int64_t last_minus_one_refresh_us = last_sync_us;
        int64_t last_plugin_tick_us = last_sync_us;
        int64_t last_plugin_push_render_us = 0;
        int64_t last_battery_guard_us = last_sync_us;
        int64_t next_wifi_reconnect_us = 0;
        size_t wifi_reconnect_attempts = 0;
        int low_battery_hits = 0;
        uint32_t last_stream_rev = GlobalTextStream().Revision();
        bool last_cli_connected = GlobalTextStream().IsCliConnected();
        bool sync_render_pending = false;

        while (true) {
            // 0. Check deferred CLI power actions (reboot / shutdown).
            const int pwr_act =
                pending_power_action_.load(std::memory_order_acquire);
            if (pwr_act != 0 &&
                esp_timer_get_time() >=
                    power_action_at_us_.load(std::memory_order_acquire)) {
                pending_power_action_.store(0, std::memory_order_release);
                if (pwr_act == 2) {
                    Shutdown();
                } else if (pwr_act == 1) {
                    ESP_LOGI(kTag, "CLI requested reboot");
                    if (cli_server_ != nullptr) {
                        cli_server_->Stop();
                    }
                    wifi_.Disconnect();
                    vTaskDelay(pdMS_TO_TICKS(50));
                    esp_restart();
                }
            }

            const bool scheduled_sync_running =
                scheduled_sync_running_.load(std::memory_order_acquire);
            const int64_t sync_finished_us =
                scheduled_sync_finished_us_.exchange(0, std::memory_order_acq_rel);
            if (sync_finished_us != 0) {
                last_sync_us = sync_finished_us;
                sync_render_pending = true;
            }

            // Handle deferred Wi-Fi lifecycle notifications safely on app_main.
            if (!scheduled_sync_running &&
                wifi_connected_event_.exchange(false, std::memory_order_acq_rel)) {
                const uint32_t ip =
                    wifi_connected_ip_.load(std::memory_order_acquire);
                if (wifi_.IsConnected()) {
                    if (cli_server_ != nullptr && ip != 0) {
                        cli_server_->OnWifiConnected(ip);
                    }
                    next_wifi_reconnect_us = 0;
                    wifi_reconnect_attempts = 0;
                    bg_sync_paused_.store(false, std::memory_order_release);
                }
            }
            if (!scheduled_sync_running &&
                wifi_stopped_event_.exchange(false, std::memory_order_acq_rel)) {
                if (cli_server_ != nullptr && !wifi_.IsConnected()) {
                    cli_server_->OnWifiDisconnected();
                }
            }

            // Hot-reload desktop slots cleanly if CLI added/replaced/removed a .n4p plugin.
            if (!scheduled_sync_running &&
                plugins_changed_event_.exchange(false, std::memory_order_acq_rel)) {
                RebindPlugins();
                RenderActiveScreen(true);
                last_plugin_tick_us = esp_timer_get_time();
            }

            // Coalesced partial refresh when CLI pushes live data to the currently visible desktop.
            {
                const uint32_t dirty_mask =
                    plugin_data_dirty_mask_.load(std::memory_order_acquire);
                if (dirty_mask != 0) {
                    const size_t active_idx = page_manager_.ActiveIndex();
                    const uint32_t active_bit =
                        (!page_manager_.IsShowingMinusOne() && active_idx < 32)
                            ? (1U << active_idx)
                            : 0U;
                    // Clear bits for non-active slots immediately.
                    if ((dirty_mask & ~active_bit) != 0) {
                        plugin_data_dirty_mask_.fetch_and(
                            active_bit, std::memory_order_acq_rel);
                    }
                    if (active_bit != 0 && (dirty_mask & active_bit) != 0) {
                        const int64_t t_now = esp_timer_get_time();
                        if (last_plugin_push_render_us == 0 ||
                            (t_now - last_plugin_push_render_us) >=
                                kPluginPushMinRefreshIntervalUs) {
                            plugin_data_dirty_mask_.fetch_and(
                                ~active_bit, std::memory_order_acq_rel);
                            RefreshLocalTime();
                            RenderActiveScreen(false);
                            last_rendered_min = GetLocalTimeSnapshot().first.tm_min;
                            last_plugin_tick_us = esp_timer_get_time();
                            last_plugin_push_render_us = last_plugin_tick_us;
                        }
                    }
                }
            }

            // Execute CLI-requested full screen render (e.g. from network.refresh).
            if (full_render_requested_.exchange(false, std::memory_order_acq_rel)) {
                RefreshLocalTime();
                if (page_manager_.IsShowingMinusOne()) {
                    minus_one_.SetMetrics(SampleMetricsThreadSafe());
                }
                RenderActiveScreen(true);
                last_rendered_min = GetLocalTimeSnapshot().first.tm_min;
                if (render_done_sem_ != nullptr) {
                    xSemaphoreGive(render_done_sem_);
                }
            }

            // Reflect unexpected Wi-Fi drop immediately, power down unassociated RF,
            // and arm exponential-backoff auto-reconnect when in always-on / standby-net mode.
            if (!scheduled_sync_running &&
                wifi_dropped_event_.exchange(false, std::memory_order_acq_rel) &&
                !wifi_.IsConnected()) {
                wifi_.Disconnect();
                wifi_icon_.store(WifiIconState::kOff, std::memory_order_release);
                net_alert_.store("网络断开", std::memory_order_release);
                page_manager_.RefreshStatusBarPartial(BuildStatusBarState());
                const Note4Config drop_cfg = GetConfigCopy();
                if (drop_cfg.wifi_ssid[0] != '\0' &&
                    drop_cfg.wifi_mode != Note4WifiMode::kOffline &&
                    (drop_cfg.wifi_mode == Note4WifiMode::kAlwaysOn ||
                     drop_cfg.standby_network)) {
                    const size_t backoff_idx = std::min(
                        wifi_reconnect_attempts,
                        sizeof(kWifiReconnectBackoffSec) /
                                sizeof(kWifiReconnectBackoffSec[0]) -
                            1);
                    next_wifi_reconnect_us =
                        esp_timer_get_time() +
                        kWifiReconnectBackoffSec[backoff_idx] * 1000000LL;
                    ESP_LOGW(kTag,
                             "Wi-Fi dropped in always-on mode: RF stopped, auto-reconnect in %llds",
                             static_cast<long long>(
                                 kWifiReconnectBackoffSec[backoff_idx]));
                } else {
                    next_wifi_reconnect_us = 0;
                    ESP_LOGW(kTag, "Wi-Fi dropped: RF stopped & periodic sync paused");
                }
            }

            // Reflect CLI / BLE / Wi-Fi status bar updates immediately.
            const bool cli_now = GlobalTextStream().IsCliConnected();
            const bool sb_dirty =
                status_bar_dirty_.exchange(false, std::memory_order_acq_rel);
            if (cli_now != last_cli_connected || sb_dirty) {
                last_cli_connected = cli_now;
                page_manager_.RefreshStatusBarPartial(BuildStatusBarState());
            }

            // Compute event-driven sleep duration so Desktop 1 sleeps cleanly up to
            // the next minute rollover (allowing deep automatic light sleep on battery),
            // while async CLI/Wi-Fi/BLE events wake WaitButton() in <1ms via WakeWait().
            const int64_t wait_now_us = esp_timer_get_time();
            const Note4Config wait_cfg = GetConfigCopy();
            const TickType_t poll_ticks = sync_render_pending ? 0 :
                ComputeIdleWaitTicks(wait_now_us, wait_cfg, last_minus_one_refresh_us,
                                     last_plugin_tick_us, last_plugin_push_render_us,
                                     last_sync_us, last_switch_us, last_battery_guard_us,
                                     next_wifi_reconnect_us);
            ZectrixButtonEvent event;
            const bool has_btn = board_.WaitButton(&event, poll_ticks);

            if (has_btn) {
                // Simultaneous UP + DOWN long-press (3s) -> Shutdown everywhere.
                if (event.button == ZectrixButton::kUpDown &&
                    event.action == ZectrixButtonAction::kLongPress) {
                    Shutdown();
                }

                // Long-press OK (1.5s) enters official-style Settings page.
                if (event.button == ZectrixButton::kOk &&
                    event.action == ZectrixButtonAction::kLongPress) {
                    OpenSettings();
                    RefreshLocalTime();
                    if (page_manager_.IsShowingMinusOne()) {
                        minus_one_.SetMetrics(SampleMetricsThreadSafe());
                    }
                    RenderActiveScreen(false);
                    last_rendered_min = GetLocalTimeSnapshot().first.tm_min;
                    last_switch_us = esp_timer_get_time();
                    last_minus_one_refresh_us = last_switch_us;
                    continue;
                }

                // Long-press UP / DOWN (1.5s) switches between Desktops & Minus-One screen.
                if (event.action == ZectrixButtonAction::kLongPress) {
                    if (page_manager_.IsShowingMinusOne()) {
                        if (event.button == ZectrixButton::kDown) {
                            page_manager_.ExitMinusOne();
                            RefreshLocalTime();
                            RenderActiveScreen(false);
                            last_rendered_min =
                                GetLocalTimeSnapshot().first.tm_min;
                            last_switch_us = esp_timer_get_time();
                        }
                    } else {
                        if (event.button == ZectrixButton::kUp) {
                            // On Desktop 1 (slot 0), long-press UP enters Minus-One Screen.
                            if (page_manager_.ActiveIndex() == 0 &&
                                page_manager_.ShowMinusOne()) {
                                minus_one_.SetMetrics(SampleMetricsThreadSafe());
                                last_stream_rev = GlobalTextStream().Revision();
                                RenderActiveScreen(false);
                                last_minus_one_refresh_us = esp_timer_get_time();
                            } else if (CycleVisiblePage(-1)) {
                                RenderActiveScreen(false);
                                last_switch_us = esp_timer_get_time();
                            }
                        } else if (event.button == ZectrixButton::kDown) {
                            if (CycleVisiblePage(1)) {
                                RenderActiveScreen(false);
                                last_switch_us = esp_timer_get_time();
                            }
                        }
                    }
                    continue;
                }

                // Double-click OK triggers in-desktop quick action (e.g. clear completed tasks).
                if (event.button == ZectrixButton::kOk &&
                    event.action == ZectrixButtonAction::kDoubleClick) {
                    if (!page_manager_.IsShowingMinusOne()) {
                        Note4Page* active = page_manager_.ActivePage();
                        if (active != nullptr && active->OnOkDoubleClick()) {
                            RefreshLocalTime();
                            RenderActiveScreen(false);
                            last_rendered_min =
                                GetLocalTimeSnapshot().first.tm_min;
                            last_plugin_tick_us = esp_timer_get_time();
                        }
                    }
                    continue;
                }

                // Short-press UP / DOWN is reserved for in-desktop paging / selection.
                if (event.action == ZectrixButtonAction::kClick) {
                    if (page_manager_.IsShowingMinusOne()) {
                        if (event.button == ZectrixButton::kOk) {
                            if (GlobalTextStream().HasActiveStream()) {
                                GlobalTextStream().Clear();
                                last_stream_rev = GlobalTextStream().Revision();
                            }
                            minus_one_.SetMetrics(SampleMetricsThreadSafe());
                            RenderActiveScreen(true);
                            last_minus_one_refresh_us = esp_timer_get_time();
                        }
                    } else {
                        if (event.button == ZectrixButton::kOk) {
                            ESP_LOGI(kTag, "OK pressed: manual sync & refresh");
                            if (!scheduled_sync_running_.load(std::memory_order_acquire) &&
                                HasWifiCredentials() &&
                                GetConfigCopy().wifi_mode !=
                                    Note4WifiMode::kOffline) {
                                RunSyncAll(true, nullptr);
                                last_sync_us = esp_timer_get_time();
                            }
                            RefreshLocalTime();
                            RenderActiveScreen(true);
                            last_rendered_min =
                                GetLocalTimeSnapshot().first.tm_min;
                        } else if (event.button == ZectrixButton::kUp ||
                                   event.button == ZectrixButton::kDown) {
                            Note4Page* active = page_manager_.ActivePage();
                            const int delta =
                                (event.button == ZectrixButton::kUp) ? -1 : 1;
                            if (active != nullptr &&
                                active->OnUpDownClick(delta)) {
                                RefreshLocalTime();
                                RenderActiveScreen(false);
                                last_rendered_min =
                                    GetLocalTimeSnapshot().first.tm_min;
                            }
                        }
                    }
                }
                continue;
            }

            const int64_t now_us = esp_timer_get_time();
            const Note4Config cfg = GetConfigCopy();

            if (sync_render_pending) {
                sync_render_pending = false;
                if (page_manager_.IsShowingMinusOne()) {
                    page_manager_.RefreshStatusBarPartial(BuildStatusBarState());
                } else {
                    RenderActiveScreen(false);
                    last_rendered_min = GetLocalTimeSnapshot().first.tm_min;
                }
            }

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
                    minus_one_.SetMetrics(SampleMetricsThreadSafe());
                    RenderActiveScreen(false);
                }
            }

            // Active-only live desktop periodic partial refresh (e.g. 15s local elapsed timers).
            if (!page_manager_.IsShowingMinusOne()) {
                Note4Page* active = page_manager_.ActivePage();
                int64_t tick_interval_us = 0;
                if (active != nullptr &&
                    active->NeedsPeriodicPartialRefresh(now_us,
                                                        &tick_interval_us) &&
                    (now_us - last_plugin_tick_us) >= tick_interval_us) {
                    last_plugin_tick_us = now_us;
                    RefreshLocalTime();
                    RenderActiveScreen(false);
                    last_rendered_min = GetLocalTimeSnapshot().first.tm_min;
                }
            }

            // Automatic Wi-Fi reconnect with exponential backoff for always-on /
            // standby-network mode (keeps long-running Desktop 2 alive across AP hiccups).
            if (!scheduled_sync_running && next_wifi_reconnect_us > 0 &&
                now_us >= next_wifi_reconnect_us) {
                if (cfg.wifi_ssid[0] != '\0' &&
                    cfg.wifi_mode != Note4WifiMode::kOffline &&
                    (cfg.wifi_mode == Note4WifiMode::kAlwaysOn ||
                     cfg.standby_network) &&
                    !wifi_.IsConnected()) {
                    ESP_LOGI(kTag, "attempting automatic Wi-Fi reconnect (#%u)...",
                             static_cast<unsigned>(wifi_reconnect_attempts + 1));
                    const Note4WifiConnectResult rc =
                        wifi_.Connect(cfg.wifi_ssid, cfg.wifi_password, 10000);
                    if (rc == Note4WifiConnectResult::kConnected) {
                        next_wifi_reconnect_us = 0;
                        wifi_reconnect_attempts = 0;
                        bg_sync_paused_.store(false, std::memory_order_release);
                        wifi_icon_.store(wifi_.GetIconState(),
                                         std::memory_order_release);
                        net_alert_.store(nullptr, std::memory_order_release);
                        status_bar_dirty_.store(true, std::memory_order_release);
                        ESP_LOGI(kTag, "automatic Wi-Fi reconnect succeeded");
                    } else {
                        ++wifi_reconnect_attempts;
                        const size_t backoff_idx = std::min(
                            wifi_reconnect_attempts,
                            sizeof(kWifiReconnectBackoffSec) /
                                    sizeof(kWifiReconnectBackoffSec[0]) -
                                1);
                        next_wifi_reconnect_us =
                            esp_timer_get_time() +
                            kWifiReconnectBackoffSec[backoff_idx] * 1000000LL;
                        ESP_LOGW(kTag,
                                 "Wi-Fi reconnect failed; next retry in %llds",
                                 static_cast<long long>(
                                     kWifiReconnectBackoffSec[backoff_idx]));
                    }
                } else {
                    next_wifi_reconnect_us = 0;
                    wifi_reconnect_attempts = 0;
                }
            }

            // Let the UI keep consuming input while timed network sync runs.
            const int64_t sync_interval_us =
                static_cast<int64_t>(
                    std::max<uint16_t>(5, cfg.refresh_interval_min)) *
                60LL * 1000000LL;
            if (!scheduled_sync_running && cfg.wifi_ssid[0] != '\0' &&
                cfg.wifi_mode != Note4WifiMode::kOffline &&
                !bg_sync_paused_.load(std::memory_order_acquire) &&
                (now_us - last_sync_us) >= sync_interval_us) {
                last_sync_us = now_us;
                StartScheduledSync();
            }

            // Automatic desktop page rotation (only when on desktop pages).
            if (!page_manager_.IsShowingMinusOne() &&
                cfg.switch_interval_min > 0) {
                const int64_t sw_us =
                    static_cast<int64_t>(cfg.switch_interval_min) * 60LL *
                    1000000LL;
                if ((now_us - last_switch_us) >= sw_us) {
                    last_switch_us = now_us;
                    if (CycleVisiblePage(1)) {
                        RenderActiveScreen(false);
                    }
                }
            }

            // Minute rollover update + hourly voice chime ("现在是十二点整").
            RefreshLocalTime();
            const auto [cur_tm, cur_time_valid] = GetLocalTimeSnapshot();
            if (cur_time_valid && cur_tm.tm_min != last_rendered_min) {
                last_rendered_min = cur_tm.tm_min;
                if (!page_manager_.IsShowingMinusOne()) {
                    // Use fast partial refresh (auto-promotes to full every 10 updates).
                    RenderActiveScreen(false);
                }

                if (cfg.hourly_chime && cur_tm.tm_min == 0 &&
                    cur_tm.tm_hour != last_chimed_hour) {
                    last_chimed_hour = cur_tm.tm_hour;
                    note4_audio::SpeakHour(board_, cur_tm.tm_hour,
                                           cfg.use_24h, cfg.volume);
                }
            }

            // Periodic low-battery protection: cleanly shut down and cut VBAT latch
            // before voltage drops into an endless brownout-reboot loop.
            if ((now_us - last_battery_guard_us) >= kBatteryGuardIntervalUs) {
                last_battery_guard_us = now_us;
                const ZectrixPowerSnapshot pwr = board_.ReadPowerSnapshot();
                if (pwr.battery_valid && !pwr.charge.power_present &&
                    pwr.battery_mv >= 2000 &&
                    pwr.battery_mv <= kLowBatteryShutdownMv) {
                    if (++low_battery_hits >= kLowBatteryConfirmSamples) {
                        ESP_LOGW(kTag,
                                 "critical low battery (%umV): initiating safe shutdown",
                                 static_cast<unsigned>(pwr.battery_mv));
                        Shutdown();
                    }
                } else {
                    low_battery_hits = 0;
                }
            }
        }
    }

private:
    void ConfigurePowerManagement() {
#if CONFIG_PM_ENABLE
        esp_pm_config_t pm_cfg = {};
        pm_cfg.max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
        pm_cfg.min_freq_mhz = 40;
#if CONFIG_FREERTOS_USE_TICKLESS_IDLE
        pm_cfg.light_sleep_enable = true;
#else
        pm_cfg.light_sleep_enable = false;
#endif
        const esp_err_t err = esp_pm_configure(&pm_cfg);
        if (err != ESP_OK) {
            ESP_LOGW(kTag, "esp_pm_configure failed: %s", esp_err_to_name(err));
        } else {
            ESP_LOGI(kTag, "PM enabled (%d -> 40 MHz, light_sleep=%d)",
                     CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
                     pm_cfg.light_sleep_enable ? 1 : 0);
        }
#endif
    }

    TickType_t ComputeIdleWaitTicks(int64_t now_us, const Note4Config& cfg,
                                    int64_t last_minus_one_refresh_us,
                                    int64_t last_plugin_tick_us,
                                    int64_t last_plugin_push_render_us,
                                    int64_t last_sync_us,
                                    int64_t last_switch_us,
                                    int64_t last_battery_guard_us,
                                    int64_t next_wifi_reconnect_us) {
        int64_t wait_us = 60LL * 1000000LL;
        auto clamp_until = [&](int64_t target_us) {
            const int64_t rem = target_us - now_us;
            if (rem <= 0) {
                wait_us = 0;
            } else if (rem < wait_us) {
                wait_us = rem;
            }
        };

        if (pending_power_action_.load(std::memory_order_acquire) != 0) {
            clamp_until(power_action_at_us_.load(std::memory_order_acquire));
        }
        const bool sync_running = scheduled_sync_running_.load(std::memory_order_acquire);
        if ((!sync_running &&
             (wifi_connected_event_.load(std::memory_order_acquire) ||
              wifi_stopped_event_.load(std::memory_order_acquire) ||
              wifi_dropped_event_.load(std::memory_order_acquire) ||
              plugins_changed_event_.load(std::memory_order_acquire))) ||
            scheduled_sync_finished_us_.load(std::memory_order_acquire) != 0 ||
            full_render_requested_.load(std::memory_order_acquire) ||
            status_bar_dirty_.load(std::memory_order_acquire)) {
            wait_us = 0;
        }

        if (page_manager_.IsShowingMinusOne()) {
            if (GlobalTextStream().HasActiveStream()) {
                wait_us = std::min<int64_t>(wait_us, 200000LL);
            } else {
                clamp_until(last_minus_one_refresh_us + kMinusOneMonitorIntervalUs);
            }
        } else {
            const size_t active_idx = page_manager_.ActiveIndex();
            if (active_idx < 32 &&
                (plugin_data_dirty_mask_.load(std::memory_order_acquire) &
                 (1U << active_idx)) != 0) {
                clamp_until(last_plugin_push_render_us +
                            kPluginPushMinRefreshIntervalUs);
            }
            Note4Page* active = page_manager_.ActivePage();
            int64_t tick_iv_us = 0;
            if (active != nullptr &&
                active->NeedsPeriodicPartialRefresh(now_us, &tick_iv_us)) {
                clamp_until(last_plugin_tick_us + tick_iv_us);
            }
            if (cfg.switch_interval_min > 0) {
                const int64_t sw_us =
                    static_cast<int64_t>(cfg.switch_interval_min) * 60LL *
                    1000000LL;
                clamp_until(last_switch_us + sw_us);
            }
        }

        if (!sync_running && cfg.wifi_ssid[0] != '\0' &&
            cfg.wifi_mode != Note4WifiMode::kOffline &&
            !bg_sync_paused_.load(std::memory_order_acquire)) {
            const int64_t sync_iv_us =
                static_cast<int64_t>(
                    std::max<uint16_t>(5, cfg.refresh_interval_min)) *
                60LL * 1000000LL;
            clamp_until(last_sync_us + sync_iv_us);
        }

        if (!sync_running && next_wifi_reconnect_us > 0) {
            clamp_until(next_wifi_reconnect_us);
        }

        clamp_until(last_battery_guard_us + kBatteryGuardIntervalUs);

        // Align wakeup cleanly to the next minute rollover (:00) when clock is valid.
        std::tm cur_tm = {};
        if (note4_time::GetLocalTime(&cur_tm)) {
            const int sec_left = std::clamp(60 - cur_tm.tm_sec, 1, 60);
            const int64_t min_rollover_us =
                static_cast<int64_t>(sec_left) * 1000000LL + 150000LL;
            wait_us = std::min(wait_us, min_rollover_us);
        }

        const int64_t wait_ms = std::clamp<int64_t>(wait_us / 1000LL, 50LL, 60000LL);
        return pdMS_TO_TICKS(static_cast<uint32_t>(wait_ms));
    }

    std::pair<std::tm, bool> GetLocalTimeSnapshot() const {
        std::lock_guard<std::mutex> lock(time_mutex_);
        return {local_tm_, time_valid_};
    }

    Note4Config GetConfigCopy() const {
        std::lock_guard<std::mutex> lock(config_mutex_);
        return config_;
    }

    bool HasWifiCredentials() const {
        std::lock_guard<std::mutex> lock(config_mutex_);
        return config_.wifi_ssid[0] != '\0';
    }

    Note4SysMetrics SampleMetricsThreadSafe() {
        std::lock_guard<std::mutex> lock(metrics_mutex_);
        return metrics_sampler_.Sample(board_);
    }

    void StartCliServer() {
        Note4CliHostCallbacks cb;
        cb.firmware_version = kNote4FirmwareVersion;
        cb.text_stream = &GlobalTextStream();
        cb.plugin_manager = &GlobalPluginManager();
        cb.wifi_manager = &wifi_;

        cb.get_hardware_snapshot = [this]() {
            Note4CliHardwareSnapshot snap;
            const Note4DeviceAboutInfo about = CollectAboutInfo();
            snap.app_name = about.app_name ? about.app_name : "";
            snap.firmware_version =
                about.firmware_version ? about.firmware_version : kNote4FirmwareVersion;
            snap.build_time = about.build_time ? about.build_time : "";
            snap.idf_version = about.idf_version ? about.idf_version : "";
            snap.rtc_ok = about.rtc_ok;

            std::tm tm_now = {};
            if (note4_time::GetLocalTime(&tm_now)) {
                char ts[32] = {};
                std::strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm_now);
                snap.rtc_time_valid = true;
                snap.rtc_time = ts;
            }

            snap.metrics = SampleMetricsThreadSafe();
            snap.power = board_.ReadPowerSnapshot();
            snap.active_desktop_slot =
                page_manager_.IsShowingMinusOne()
                    ? 0
                    : (page_manager_.ActiveIndex() + 1);
            return snap;
        };

        cb.get_config = [this]() { return GetConfigCopy(); };

        cb.save_and_apply_config = [this](const Note4Config& new_cfg) {
            esp_err_t save_err = ESP_OK;
            {
                std::lock_guard<std::mutex> lock(config_mutex_);
                config_ = new_cfg;
                save_err = config_store_.Save(config_);
            }
            if (save_err == ESP_OK) {
                if (new_cfg.wifi_mode != Note4WifiMode::kOffline &&
                    new_cfg.wifi_ssid[0] != '\0') {
                    bg_sync_paused_.store(false, std::memory_order_release);
                }
                ApplyRuntimeConfig();
                GlobalPluginManager().UpdateHostContext(BuildHostContext());
            }
            return save_err;
        };

        cb.on_wifi_config_updated = [this](bool /*keep_wifi_connected*/) {
            wifi_icon_.store(wifi_.GetIconState(), std::memory_order_release);
            net_alert_.store(nullptr, std::memory_order_release);
            status_bar_dirty_.store(true, std::memory_order_release);
            if (wifi_.IsConnected()) {
                const auto live = wifi_.GetLiveInfo();
                if (live.ipv4_addr != 0) {
                    wifi_connected_ip_.store(live.ipv4_addr,
                                             std::memory_order_release);
                    wifi_connected_event_.store(true, std::memory_order_release);
                }
            }
            board_.WakeWait();
        };

        cb.on_wifi_cleared = [this]() {
            {
                std::lock_guard<std::mutex> lock(config_mutex_);
                std::memset(config_.wifi_ssid, 0, sizeof(config_.wifi_ssid));
                std::memset(config_.wifi_password, 0,
                            sizeof(config_.wifi_password));
                config_store_.Save(config_);
            }
            bg_sync_paused_.store(true, std::memory_order_release);
            wifi_icon_.store(WifiIconState::kOff, std::memory_order_release);
            net_alert_.store(nullptr, std::memory_order_release);
            status_bar_dirty_.store(true, std::memory_order_release);
            board_.WakeWait();
        };

        cb.run_network_refresh =
            [this](const std::string& target, bool render_screen,
                   bool keep_wifi_connected) {
                return HandleCliNetworkRefresh(target, render_screen,
                                               keep_wifi_connected);
            };

        cb.request_reboot = [this](uint32_t delay_ms) {
            power_action_at_us_.store(
                esp_timer_get_time() + static_cast<int64_t>(delay_ms) * 1000LL,
                std::memory_order_release);
            pending_power_action_.store(1, std::memory_order_release);
            board_.WakeWait();
        };

        cb.request_shutdown = [this](uint32_t delay_ms) {
            power_action_at_us_.store(
                esp_timer_get_time() + static_cast<int64_t>(delay_ms) * 1000LL,
                std::memory_order_release);
            pending_power_action_.store(2, std::memory_order_release);
            board_.WakeWait();
        };

        cb.on_ble_state_changed = [this](BleIconState state) {
            ble_icon_.store(state, std::memory_order_release);
            status_bar_dirty_.store(true, std::memory_order_release);
            board_.WakeWait();
        };

        cb.on_cli_session_changed = [this]() {
            status_bar_dirty_.store(true, std::memory_order_release);
            board_.WakeWait();
        };

        cb.on_plugin_data_updated = [this](size_t slot_index) {
            if (slot_index < 32) {
                plugin_data_dirty_mask_.fetch_or(
                    1U << slot_index, std::memory_order_acq_rel);
                board_.WakeWait();
            }
        };

        cli_server_ = std::make_unique<Note4CliServer>(std::move(cb));
        cli_server_->Start(Note4CliServer::kDefaultHttpPort);
    }

    Note4CliRefreshResult HandleCliNetworkRefresh(const std::string& target,
                                                  bool render_screen,
                                                  bool keep_wifi_connected) {
        const int64_t start_us = esp_timer_get_time();
        Note4CliRefreshResult out;
        out.target = target;

        Note4SyncProviderFilter filter = nullptr;
        if (target == "time") {
            filter = [](const Note4SyncProvider& p) {
                return p.id() != nullptr && std::strcmp(p.id(), "time") == 0;
            };
        } else if (target == "plugins") {
            filter = [](const Note4SyncProvider& p) {
                return p.id() == nullptr || std::strcmp(p.id(), "time") != 0;
            };
        } else if (target == "weather") {
            filter = [](const Note4SyncProvider& p) {
                return p.HasWeatherData();
            };
        }

        const Note4Config cfg = GetConfigCopy();
        Note4SyncReport report;
        {
            std::lock_guard<std::mutex> lock(sync_mutex_);
            net_alert_.store(nullptr, std::memory_order_release);
            // Keep Wi-Fi up temporarily if target=="weather" so direct fallback
            // fetch can still run before on-demand power-saving disconnect.
            const bool defer_disconnect =
                (!keep_wifi_connected && target == "weather");
            report = sync_manager_.SyncAll(
                cfg, true, nullptr, filter,
                keep_wifi_connected || defer_disconnect);

            // If target=="weather" and no weather plugin matched, fetch configured
            // weather provider directly while Wi-Fi is still connected.
            if (target == "weather" && report.providers_total == 0 &&
                report.wifi_connected && wifi_.IsConnected() &&
                cfg.IsWeatherActivated()) {
                Note4WeatherSnapshot w;
                if (note4_weather::FetchWeather(cfg, &w, 10000) == ESP_OK) {
                    note4_weather::SaveCache(w);
                    report.providers_total = 1;
                    report.providers_succeeded = 1;
                    report.synced_provider_ids.emplace_back("weather");
                    report.status = Note4SyncStatus::kOk;
                    report.final_wifi_icon = wifi_.GetIconState();
                }
            }

            if (defer_disconnect &&
                cfg.wifi_mode != Note4WifiMode::kAlwaysOn &&
                !cfg.standby_network && wifi_.IsConnected()) {
                wifi_.Disconnect();
            }

            wifi_icon_.store(report.final_wifi_icon, std::memory_order_release);
            if (report.status == Note4SyncStatus::kOk) {
                net_alert_.store(nullptr, std::memory_order_release);
                bg_sync_paused_.store(false, std::memory_order_release);
                RefreshLocalTime();
            } else if (report.status == Note4SyncStatus::kDisconnected) {
                net_alert_.store("网络断开", std::memory_order_release);
                bg_sync_paused_.store(true, std::memory_order_release);
            } else if (report.status == Note4SyncStatus::kNetworkError) {
                net_alert_.store("网络异常", std::memory_order_release);
                RefreshLocalTime();
            } else {
                bg_sync_paused_.store(true, std::memory_order_release);
            }
        }

        out.status = SyncStatusToStr(report.status);
        out.synced_providers = report.synced_provider_ids;
        out.message = report.summary;
        out.time_synced =
            std::find(report.synced_provider_ids.begin(),
                      report.synced_provider_ids.end(),
                      "time") != report.synced_provider_ids.end();

        std::tm tm_now = {};
        if (note4_time::GetLocalTime(&tm_now)) {
            char ts[32] = {};
            std::strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm_now);
            out.has_local_time = true;
            out.local_time = ts;
        }

        if (target == "all" || target == "weather" || target == "plugins") {
            Note4WeatherSnapshot w;
            if (note4_weather::LoadCache(&w) == ESP_OK && w.valid) {
                const char* loc = cfg.location_name[0] != '\0'
                                      ? cfg.location_name
                                      : Note4Config::kDefaultLocationName;
                char wbuf[96] = {};
                if (w.aqi_valid) {
                    std::snprintf(wbuf, sizeof(wbuf), "%s %d°C %s · AQI %d",
                                  loc, w.current_temp,
                                  WmoShortLabelZh(w.current_wmo_code),
                                  w.current_aqi);
                } else {
                    std::snprintf(wbuf, sizeof(wbuf), "%s %d°C %s", loc,
                                  w.current_temp,
                                  WmoShortLabelZh(w.current_wmo_code));
                }
                out.has_weather_summary = true;
                out.weather_summary = wbuf;
            }
        }

        if (render_screen && render_done_sem_ != nullptr) {
            // Drain any stale semaphore token, request full render on app_main, wait up to 4s.
            xSemaphoreTake(render_done_sem_, 0);
            full_render_requested_.store(true, std::memory_order_release);
            board_.WakeWait();
            out.screen_refreshed =
                (xSemaphoreTake(render_done_sem_, pdMS_TO_TICKS(4000)) == pdTRUE);
        }

        const int64_t elapsed_ms =
            std::max<int64_t>(0, (esp_timer_get_time() - start_us) / 1000LL);
        out.duration_ms = static_cast<uint64_t>(elapsed_ms);
        return out;
    }

    void RebindPlugins() {
        const size_t prev_count = page_manager_.PageCount();
        {
            std::lock_guard<std::mutex> lock(sync_mutex_);
            GlobalPluginManager().BindToManagers(page_manager_, sync_manager_,
                                                 {&time_sync_});
        }
        const size_t new_count = page_manager_.PageCount();
        // Auto-enable newly installed desktop slots in visible_pages_mask so
        // CLI-installed desktops are immediately visible and synced.
        if (prev_count > 0 && new_count > prev_count) {
            std::lock_guard<std::mutex> lock(config_mutex_);
            bool mask_changed = false;
            for (size_t i = prev_count; i < new_count && i < 32; ++i) {
                const uint32_t bit = 1U << i;
                if ((config_.visible_pages_mask & bit) == 0) {
                    config_.visible_pages_mask |= bit;
                    mask_changed = true;
                }
            }
            if (mask_changed) {
                const esp_err_t save_err = config_store_.Save(config_);
                if (save_err != ESP_OK) {
                    ESP_LOGW(kTag, "failed to save visible_pages_mask: %s",
                             esp_err_to_name(save_err));
                }
            }
        }
        EnsureActivePageVisible();
    }

    void EnsureActivePageVisible() {
        const size_t n = page_manager_.PageCount();
        if (n == 0) {
            return;
        }
        std::lock_guard<std::mutex> lock(config_mutex_);
        const size_t cur = page_manager_.ActiveIndex();
        if (cur < 32 && (config_.visible_pages_mask & (1U << cur)) != 0) {
            return;
        }
        for (size_t i = 0; i < n && i < 32; ++i) {
            if ((config_.visible_pages_mask & (1U << i)) != 0) {
                page_manager_.SetActiveIndex(i);
                return;
            }
        }
        // Fallback: if all existing pages were hidden by a stale mask, re-enable slot 0.
        config_.visible_pages_mask |= 0x01U;
        page_manager_.SetActiveIndex(0);
    }

    Note4PluginHostContext BuildHostContext(
        const ZectrixPowerSnapshot* pre_sampled_power = nullptr) {
        Note4PluginHostContext ctx;
        const auto [tm_copy, valid] = GetLocalTimeSnapshot();
        ctx.local_tm = tm_copy;
        ctx.time_valid = valid;
        ctx.config = GetConfigCopy();
        ctx.power = pre_sampled_power != nullptr ? *pre_sampled_power
                                                 : board_.ReadPowerSnapshot();
        return ctx;
    }

    void ApplyRuntimeConfig() {
        const Note4Config cfg = GetConfigCopy();
        board_.SetLedEnabled(cfg.led_enabled);
        esp_log_level_set("*", cfg.log_enabled ? ESP_LOG_INFO : ESP_LOG_ERROR);

        if (cfg.wifi_mode == Note4WifiMode::kOffline ||
            cfg.wifi_ssid[0] == '\0') {
            wifi_.Disconnect();
            wifi_icon_.store(WifiIconState::kOff, std::memory_order_release);
            bg_sync_paused_.store(true, std::memory_order_release);
            if (cfg.wifi_mode == Note4WifiMode::kOffline) {
                net_alert_.store(nullptr, std::memory_order_release);
            }
        }
    }

    void RefreshLocalTime() {
        std::tm tm_now = {};
        if (note4_time::GetLocalTime(&tm_now)) {
            std::lock_guard<std::mutex> lock(time_mutex_);
            local_tm_ = tm_now;
            time_valid_ = true;
        }
    }

    bool CycleVisiblePage(int delta) {
        const size_t n = page_manager_.PageCount();
        if (n <= 1) {
            return false;
        }
        const uint32_t mask = GetConfigCopy().visible_pages_mask;
        const size_t cur = page_manager_.ActiveIndex();
        for (size_t step = 1; step < n; ++step) {
            const size_t offset = (delta < 0) ? (n - step) : step;
            const size_t candidate = (cur + offset) % n;
            if (candidate < 32 && (mask & (1U << candidate)) != 0) {
                page_manager_.SetActiveIndex(candidate);
                return true;
            }
        }
        return false;
    }

    void StartScheduledSync() {
        scheduled_sync_running_.store(true, std::memory_order_release);
        // Sync writes NVS, so this task needs an internal-RAM stack.
        if (xTaskCreate(
                [](void* arg) {
                    auto& app = *static_cast<Note4App*>(arg);
                    app.RunSyncAll(false, nullptr);
                    app.scheduled_sync_finished_us_.store(
                        esp_timer_get_time(), std::memory_order_release);
                    app.scheduled_sync_running_.store(false, std::memory_order_release);
                    app.board_.WakeWait();
                    vTaskDelete(nullptr);
                },
                "note4_sync", 11264, this, 1, nullptr) != pdPASS) {
            scheduled_sync_running_.store(false, std::memory_order_release);
            ESP_LOGW(kTag, "could not start scheduled network sync");
        }
    }

    void RunSyncAll(bool manual_trigger,
                    std::function<void(const char*)> ui_progress) {
        std::lock_guard<std::mutex> lock(sync_mutex_);
        net_alert_.store(nullptr, std::memory_order_release);
        const Note4Config cfg = GetConfigCopy();

        const Note4SyncReport report = sync_manager_.SyncAll(
            cfg, manual_trigger,
            [&](const char* msg, WifiIconState icon) {
                wifi_icon_.store(icon, std::memory_order_release);
                if (ui_progress) {
                    ui_progress(msg);
                }
            });

        wifi_icon_.store(report.final_wifi_icon, std::memory_order_release);

        switch (report.status) {
            case Note4SyncStatus::kOk:
                net_alert_.store(nullptr, std::memory_order_release);
                bg_sync_paused_.store(false, std::memory_order_release);
                RefreshLocalTime();
                break;
            case Note4SyncStatus::kDisconnected:
                net_alert_.store("网络断开", std::memory_order_release);
                bg_sync_paused_.store(true, std::memory_order_release);
                break;
            case Note4SyncStatus::kNetworkError:
                net_alert_.store("网络异常", std::memory_order_release);
                RefreshLocalTime();
                break;
            case Note4SyncStatus::kUnconfigured:
            case Note4SyncStatus::kOfflineMode:
                net_alert_.store(nullptr, std::memory_order_release);
                bg_sync_paused_.store(true, std::memory_order_release);
                break;
        }
    }

    StatusBarState BuildStatusBarState(
        const ZectrixPowerSnapshot* pre_sampled_power = nullptr) {
        const ZectrixPowerSnapshot power =
            pre_sampled_power != nullptr ? *pre_sampled_power
                                         : board_.ReadPowerSnapshot();
        StatusBarState status;
        status.wifi = wifi_icon_.load(std::memory_order_acquire);
        status.ble = ble_icon_.load(std::memory_order_acquire);
        status.show_ble_when_off = true;
        status.cli_connected = GlobalTextStream().IsCliConnected();
        status.net_alert = net_alert_.load(std::memory_order_acquire);
        status.ApplyPowerSnapshot(power);
        return status;
    }

    void RenderActiveScreen(bool full_refresh) {
        const ZectrixPowerSnapshot power = board_.ReadPowerSnapshot();
        if (!page_manager_.IsShowingMinusOne()) {
            GlobalPluginManager().UpdateHostContext(BuildHostContext(&power));
        }

        page_manager_.SetGlobalBold(GetConfigCopy().global_bold);
        const StatusBarState status = BuildStatusBarState(&power);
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
        info.firmware_version = kNote4FirmwareVersion;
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
        info.psram_mb = static_cast<uint32_t>(
            (psram_bytes + 512U * 1024U) / (1024U * 1024U));
        return info;
    }

    void OpenSettings() {
        Note4Config local_cfg = GetConfigCopy();
        Note4SettingsCallbacks cb;
        cb.get_status_bar = [this]() { return BuildStatusBarState(); };
        cb.on_config_changed = [this](const Note4Config& cfg) {
            const Note4Config previous = GetConfigCopy();
            const bool wifi_policy_changed = cfg.wifi_mode != previous.wifi_mode ||
                                             cfg.standby_network != previous.standby_network;
            std::unique_lock<std::mutex> sync_lock(sync_mutex_, std::defer_lock);
            if (wifi_policy_changed) {
                sync_lock.lock();
            }
            esp_err_t save_err = ESP_OK;
            {
                std::lock_guard<std::mutex> lock(config_mutex_);
                config_ = cfg;
                save_err = config_store_.Save(config_);
            }
            if (save_err != ESP_OK) {
                ESP_LOGW(kTag, "config save failed: %s",
                         esp_err_to_name(save_err));
            }
            if (cfg.wifi_mode != Note4WifiMode::kOffline &&
                cfg.wifi_ssid[0] != '\0') {
                bg_sync_paused_.store(false, std::memory_order_release);
            }
            ApplyRuntimeConfig();
            if (cfg.wifi_mode == Note4WifiMode::kOnDemand &&
                !cfg.standby_network && wifi_.IsConnected() &&
                (wifi_policy_changed ||
                 !scheduled_sync_running_.load(std::memory_order_acquire))) {
                wifi_.Disconnect();
                wifi_icon_.store(WifiIconState::kOff, std::memory_order_release);
            }
        };
        cb.on_volume_preview = [this](uint8_t vol) {
            note4_audio::PlayBeep(board_, vol);
        };
        cb.on_chime_test = [this](uint8_t vol, bool use_24h) {
            RefreshLocalTime();
            const auto [tm_snap, valid] = GetLocalTimeSnapshot();
            const int hr = valid ? tm_snap.tm_hour : 12;
            note4_audio::SpeakHour(board_, hr, use_24h, vol);
        };
        cb.on_sync_now = [this](std::function<void(const char*)> on_progress) {
            RunSyncAll(true, std::move(on_progress));
        };
        cb.on_reprovision_wifi = [this]() {
            std::lock_guard<std::mutex> lock(sync_mutex_);
            wifi_.Disconnect();
            wifi_icon_.store(WifiIconState::kOff, std::memory_order_release);
            net_alert_.store(nullptr, std::memory_order_release);
            bg_sync_paused_.store(true, std::memory_order_release);
        };
        cb.on_reboot = [this]() {
            ESP_LOGI(kTag, "reboot requested from settings");
            if (cli_server_ != nullptr) {
                cli_server_->Stop();
            }
            wifi_.Disconnect();
            vTaskDelay(pdMS_TO_TICKS(100));
            esp_restart();
        };
        cb.on_shutdown = [this]() { Shutdown(); };
        cb.on_factory_reset = [this]() {
            ESP_LOGW(kTag, "factory reset requested from settings");
            if (cli_server_ != nullptr) {
                cli_server_->Stop();
            }
            wifi_.Disconnect();
            GlobalPluginManager().RestoreFactoryDesktops();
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

        settings_ui_.Run(&local_cfg, cb);
        EnsureActivePageVisible();
    }

    [[noreturn]] void Shutdown() {
        ESP_LOGI(kTag, "shutting down: clearing display and cutting battery latch");
        if (cli_server_ != nullptr) {
            cli_server_->Stop();
        }
        wifi_.Disconnect();
        board_.ShutdownAudio();
        page_manager_.ClearDisplay();
        board_.SetLedEnabled(false);
        board_.SetPowerLed(false);
        board_.SetAuxI2cPower(false);
        vTaskDelay(pdMS_TO_TICKS(100));
        board_.CutBatteryPower();
        vTaskDelay(pdMS_TO_TICKS(100));
        esp_deep_sleep_start();
    }

    mutable std::mutex config_mutex_;
    mutable std::mutex metrics_mutex_;
    mutable std::mutex sync_mutex_;
    mutable std::mutex time_mutex_;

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
    std::unique_ptr<Note4CliServer> cli_server_;

    std::tm local_tm_ = {};
    bool time_valid_ = false;
    std::atomic<WifiIconState> wifi_icon_{WifiIconState::kOff};
    std::atomic<BleIconState> ble_icon_{BleIconState::kOff};
    std::atomic<const char*> net_alert_{nullptr};
    std::atomic<bool> bg_sync_paused_{false};
    std::atomic<bool> scheduled_sync_running_{false};
    std::atomic<int64_t> scheduled_sync_finished_us_{0};
    std::atomic<bool> wifi_dropped_event_{false};
    std::atomic<bool> wifi_connected_event_{false};
    std::atomic<uint32_t> wifi_connected_ip_{0};
    std::atomic<bool> wifi_stopped_event_{false};
    std::atomic<bool> plugins_changed_event_{false};
    std::atomic<uint32_t> plugin_data_dirty_mask_{0};
    std::atomic<bool> status_bar_dirty_{false};
    std::atomic<bool> full_render_requested_{false};
    std::atomic<int> pending_power_action_{0};  // 1=reboot, 2=shutdown
    std::atomic<int64_t> power_action_at_us_{0};
    SemaphoreHandle_t render_done_sem_ = nullptr;
};

}  // namespace

Note4TextStream& Note4GetTextStream() { return GlobalTextStream(); }
Note4PluginManager& Note4GetPluginManager() { return GlobalPluginManager(); }

static void* PsramJsonMalloc(size_t sz) {
    return heap_caps_malloc_prefer(sz, 2,
                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
                                   MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

static void PsramJsonFree(void* ptr) { heap_caps_free(ptr); }

extern "C" void app_main(void) {
    // Route all cJSON allocations to 8MB PSRAM to preserve internal SRAM.
    cJSON_Hooks json_hooks = {&PsramJsonMalloc, &PsramJsonFree};
    cJSON_InitHooks(&json_hooks);

    void* app_mem = heap_caps_malloc_prefer(
        sizeof(Note4App), 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    auto* app = new (app_mem) Note4App();
    app->Run();
}
