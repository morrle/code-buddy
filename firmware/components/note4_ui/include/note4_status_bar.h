#ifndef NOTE4_STATUS_BAR_H_
#define NOTE4_STATUS_BAR_H_

#include <cstdint>

#include "note4_canvas.h"
#include "zectrix_board.h"

enum class WifiIconState : uint8_t {
    kOff = 0,
    kConnecting,
    kSignalWeak,
    kSignalMedium,
    kSignalStrong,
};

enum class BleIconState : uint8_t {
    kOff = 0,
    kAdvertising,
    kConnected,
};

struct StatusBarState {
    WifiIconState wifi = WifiIconState::kOff;
    BleIconState ble = BleIconState::kOff;
    bool show_ble_when_off = true;
    bool cli_connected = false;  // Show ">_" terminal icon when CLI is connected

    bool battery_valid = false;
    uint8_t battery_percent = 0;
    bool battery_charging = false;
    bool battery_full = false;
    bool battery_no_battery = false;
    bool battery_fault = false;

    uint8_t current_page = 0;
    uint8_t page_count = 1;
    const char* left_label = nullptr;
    const char* net_alert = nullptr;  // e.g. "网络异常" shown in top bar on sync failure

    void ApplyPowerSnapshot(const ZectrixPowerSnapshot& power);
};

class Note4StatusBar {
public:
    static constexpr int kHeight = 28;
    static constexpr Note4Rect kRect = {0, 0, Note4Canvas::kWidth, kHeight};
    static constexpr Note4Rect kContentRect = {
        0, kHeight, Note4Canvas::kWidth, Note4Canvas::kHeight - kHeight};

    static void Render(Note4Canvas& canvas, const StatusBarState& state);

private:
    static void DrawBattery(Note4Canvas& canvas, int x, int y,
                            const StatusBarState& state);
    static void DrawWifi(Note4Canvas& canvas, int x, int y, WifiIconState wifi);
    static void DrawBle(Note4Canvas& canvas, int x, int y, BleIconState ble);
    static void DrawPageDots(Note4Canvas& canvas, int x, int cy,
                             uint8_t current_page, uint8_t page_count);
};

#endif  // NOTE4_STATUS_BAR_H_
