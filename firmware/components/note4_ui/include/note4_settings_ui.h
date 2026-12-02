#ifndef NOTE4_SETTINGS_UI_H_
#define NOTE4_SETTINGS_UI_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "esp_err.h"
#include "note4_canvas.h"
#include "note4_config.h"
#include "note4_status_bar.h"
#include "note4_version.h"
#include "zectrix_board.h"
#include "zectrix_epd.h"

struct Note4DeviceAboutInfo {
    const char* app_name = "Zectrix NOTE4 Dashboard";
    const char* firmware_version = kNote4FirmwareVersion;
    const char* build_time = __DATE__ " " __TIME__;
    const char* idf_version = "";
    char wifi_mac[24] = {};
    uint32_t flash_mb = 16;
    uint32_t psram_mb = 8;
    bool rtc_ok = false;
};

struct Note4SettingsCallbacks {
    // Provide live status bar state (battery/wifi/ble).
    std::function<StatusBarState()> get_status_bar;

    // Persist updated config to NVS and apply live hardware effects (LED/log/bold).
    std::function<void(const Note4Config&)> on_config_changed;

    // Audio test callbacks.
    std::function<void(uint8_t volume)> on_volume_preview;
    std::function<void(uint8_t volume, bool use_24h)> on_chime_test;

    // Network & system actions invoked AFTER user confirms in modal dialog.
    // on_progress updates the live status modal on screen during sync.
    std::function<void(std::function<void(const char*)> on_progress)> on_sync_now;
    std::function<void()> on_reprovision_wifi;
    std::function<void()> on_reboot;
    std::function<void()> on_shutdown;
    std::function<void()> on_factory_reset;

    // Metadata for page selection & About page.
    std::function<size_t()> get_page_count;
    std::function<const char*(size_t index)> get_page_label;
    std::function<Note4DeviceAboutInfo()> get_about_info;
    std::function<ZectrixPowerSnapshot()> get_power_snapshot;
};

class Note4SettingsUi {
public:
    Note4SettingsUi(ZectrixBoard* board, zectrix_epd_handle_t epd,
                    Note4Canvas* shared_canvas = nullptr);

    void SetEpd(zectrix_epd_handle_t epd) { epd_ = epd; }
    void SetCanvas(Note4Canvas* shared_canvas) { canvas_ = shared_canvas; }

    // Blocking modal loop for Settings.
    // Returns when user exits root Settings via long-press UP (or long-press OK).
    // Note: Reboot / Shutdown / Factory Reset callbacks may terminate directly.
    void Run(Note4Config* config, const Note4SettingsCallbacks& cb);

    // Reusable progress toast overlay (also usable from app_main if needed).
    void ShowToast(const char* title, const char* message,
                   const StatusBarState& status, bool global_bold,
                   bool full_refresh = false);

private:
    struct MenuRow {
        std::string label;
        std::string value;
    };

    enum class MenuResult {
        kSelected,
        kBack,
        kShutdown,
    };

    enum class ConfirmResult {
        kConfirmed,
        kCancelled,
        kShutdown,
    };

    esp_err_t PushFull();
    esp_err_t PushPartial(const Note4Rect& rect);
    void DrawMenuScreen(const char* breadcrumb,
                        const std::vector<MenuRow>& rows,
                        size_t selected,
                        const char* footer,
                        const StatusBarState& status,
                        bool global_bold);
    MenuResult RunMenuLoop(const char* breadcrumb,
                           std::function<std::vector<MenuRow>()> build_rows,
                           size_t* selected,
                           const char* footer,
                           const Note4SettingsCallbacks& cb,
                           bool global_bold,
                           bool initial_full = true);
    ConfirmResult RunConfirmDialog(const char* title,
                                   const char* line1,
                                   const char* line2,
                                   const Note4SettingsCallbacks& cb,
                                   bool global_bold);

    bool RunSoundMenu(Note4Config* config, const Note4SettingsCallbacks& cb);
    bool RunVolumeOverlay(Note4Config* config, const Note4SettingsCallbacks& cb);
    bool RunDisplayMenu(Note4Config* config, const Note4SettingsCallbacks& cb);
    bool RunVisiblePagesMenu(Note4Config* config, const Note4SettingsCallbacks& cb);
    bool RunTimeWeatherMenu(Note4Config* config, const Note4SettingsCallbacks& cb);
    bool RunNetworkMenu(Note4Config* config, const Note4SettingsCallbacks& cb);
    bool RunMaintenanceMenu(Note4Config* config, const Note4SettingsCallbacks& cb);
    bool RunAboutScreen(const Note4Config& config, const Note4SettingsCallbacks& cb);

    ZectrixBoard* board_ = nullptr;
    zectrix_epd_handle_t epd_ = nullptr;
    Note4Canvas* canvas_ = nullptr;  // Borrowed from PageManager (saves 15 KB DRAM)
    bool has_base_frame_ = false;
    int partial_count_ = 0;
};

#endif  // NOTE4_SETTINGS_UI_H_
