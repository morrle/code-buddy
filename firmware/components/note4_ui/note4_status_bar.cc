#include "note4_status_bar.h"

#include <algorithm>
#include <cstdio>

#include "status_bar_icons.h"

namespace {

constexpr int kPaddingX = 10;
constexpr int kBatteryBodyWidth = 23;
constexpr int kBatteryHeight = 12;
constexpr int kBatteryTotalWidth = 26;  // 23 body + 1 gap + 2 terminal nub
constexpr int kBatteryInnerWidth = 19;  // 1px border + 1px white gap each side

void DrawBoltWithHalo(Note4Canvas& canvas, int x, int y, bool bolt_black) {
    // 1px contrasting halo around the lightning bolt for clean 1bpp legibility.
    for (int row = 0; row < note4_icons::kBoltHeight; ++row) {
        const uint32_t bits = note4_icons::kChargingBolt[row];
        for (int col = 0; col < note4_icons::kBoltWidth; ++col) {
            if ((bits & (1UL << (note4_icons::kBoltWidth - 1 - col))) == 0) {
                continue;
            }
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    canvas.Pixel(x + col + dx, y + row + dy, !bolt_black);
                }
            }
        }
    }
    canvas.DrawMask32(x, y, note4_icons::kBoltWidth, note4_icons::kBoltHeight,
                      note4_icons::kChargingBolt, bolt_black);
}

}  // namespace

void StatusBarState::ApplyPowerSnapshot(const ZectrixPowerSnapshot& power) {
    battery_valid = power.battery_valid;
    battery_percent = power.battery_percent;
    battery_charging = power.charge.charging;
    battery_full = power.charge.full;
    battery_no_battery = power.charge.no_battery;
    battery_fault = power.charge.fault;
}

void Note4StatusBar::Render(Note4Canvas& canvas, const StatusBarState& state) {
    // Clear top bar strip to crisp white.
    canvas.FillRect(0, 0, Note4Canvas::kWidth, kHeight, false);

    // Subtle macOS-style bottom hairline divider.
    canvas.HLine(0, kHeight - 1, Note4Canvas::kWidth, true);

    // Left cluster: page indicator dots + optional UTF-8 label.
    int left_x = kPaddingX;
    if (state.page_count > 1) {
        DrawPageDots(canvas, left_x, 13, state.current_page, state.page_count);
        left_x += static_cast<int>(state.page_count) * 9 + 6;
    }
    if (state.left_label != nullptr && state.left_label[0] != '\0') {
        canvas.TextUtf8(left_x, 7, state.left_label, Note4FontZh12(), true);
    }

    // Right cluster (macOS menu bar order: BLE -> Wi-Fi -> 86% -> Battery).
    int cursor_right = Note4Canvas::kWidth - kPaddingX;

    // 1. Battery capsule (26x12 at y=8..19).
    const int battery_x = cursor_right - kBatteryTotalWidth;
    DrawBattery(canvas, battery_x, 8, state);
    cursor_right = battery_x - 5;

    // 2. Exact battery percentage (e.g. "86%", "100%", or "--%").
    char pct_buf[8] = {};
    if (state.battery_no_battery || state.battery_fault) {
        std::snprintf(pct_buf, sizeof(pct_buf), "--%%");
    } else if (state.battery_valid) {
        const unsigned pct =
            state.battery_full ? 100U : std::min<unsigned>(state.battery_percent, 100U);
        std::snprintf(pct_buf, sizeof(pct_buf), "%u%%", pct);
    } else {
        std::snprintf(pct_buf, sizeof(pct_buf), "--%%");
    }
    const int pct_w = canvas.MeasureUtf8(pct_buf, Note4FontNum15());
    canvas.TextUtf8(cursor_right - pct_w, 7, pct_buf, Note4FontNum15(), true);
    cursor_right -= pct_w + 9;

    // 3. Wi-Fi signal bars (18x15 at y=6..20).
    const int wifi_x = cursor_right - note4_icons::kWifiWidth;
    DrawWifi(canvas, wifi_x, 6, state.wifi);
    cursor_right = wifi_x - 8;

    // 4. BLE rounded pill badge (25x15 at y=6..20).
    if (state.ble != BleIconState::kOff || state.show_ble_when_off) {
        const int ble_x = cursor_right - note4_icons::kBleWidth;
        DrawBle(canvas, ble_x, 6, state.ble);
        cursor_right = ble_x - 6;
    }

    // 5. CLI connected terminal badge ">_" (20x15 at y=6..20, shown only when connected).
    if (state.cli_connected) {
        const int cli_x = cursor_right - note4_icons::kCliWidth;
        canvas.DrawMask32(cli_x, 6, note4_icons::kCliWidth,
                          note4_icons::kCliHeight,
                          note4_icons::kCliConnected, true);
        cursor_right = cli_x - 7;
    }

    // 6. Optional network alert pill (e.g. "网络异常") in top navigation bar.
    if (state.net_alert != nullptr && state.net_alert[0] != '\0') {
        const int text_w = canvas.MeasureUtf8(state.net_alert, Note4FontZh12());
        const int pill_w = text_w + 10;
        const int pill_h = 16;
        const int pill_x = cursor_right - pill_w;
        const int pill_y = 6;
        const int left_end =
            left_x + ((state.left_label != nullptr && state.left_label[0] != '\0')
                          ? canvas.MeasureUtf8(state.left_label, Note4FontZh12())
                          : 0);
        if (pill_x >= left_end + 8) {
            canvas.FillRoundRect(pill_x, pill_y, pill_w, pill_h, 3, true);
            canvas.TextUtf8(pill_x + 5, pill_y + 1, state.net_alert,
                            Note4FontZh12(), false);
        }
    }
}

void Note4StatusBar::DrawBattery(Note4Canvas& canvas, int x, int y,
                                 const StatusBarState& state) {
    // Crisp macOS rounded capsule outline (23x12, r=2).
    canvas.HLine(x + 2, y, kBatteryBodyWidth - 4, true);
    canvas.HLine(x + 2, y + kBatteryHeight - 1, kBatteryBodyWidth - 4, true);
    canvas.VLine(x, y + 2, kBatteryHeight - 4, true);
    canvas.VLine(x + kBatteryBodyWidth - 1, y + 2, kBatteryHeight - 4, true);
    canvas.Pixel(x + 1, y + 1, true);
    canvas.Pixel(x + kBatteryBodyWidth - 2, y + 1, true);
    canvas.Pixel(x + 1, y + kBatteryHeight - 2, true);
    canvas.Pixel(x + kBatteryBodyWidth - 2, y + kBatteryHeight - 2, true);

    // Detached positive terminal nub (macOS signature detail).
    canvas.VLine(x + 24, y + 4, 4, true);
    canvas.VLine(x + 25, y + 5, 2, true);

    if (state.battery_no_battery || state.battery_fault) {
        // Draw crisp 'X' inside outline to indicate missing/fault battery.
        canvas.Line(x + 9, y + 3, x + 13, y + 8, true);
        canvas.Line(x + 13, y + 3, x + 9, y + 8, true);
        return;
    }

    const uint8_t pct =
        state.battery_full ? 100 : (state.battery_valid ? std::min<uint8_t>(state.battery_percent, 100) : 0);
    int fill_w = (static_cast<int>(pct) * kBatteryInnerWidth + 50) / 100;
    if (pct > 0 && fill_w == 0) {
        fill_w = 1;
    }
    if (fill_w > 0) {
        canvas.FillRect(x + 2, y + 2, fill_w, kBatteryHeight - 4, true);
    }

    if (state.battery_charging || state.battery_full) {
        // Center bolt across the 23x12 body: x + 7, y + 1.
        DrawBoltWithHalo(canvas, x + 7, y + 1, true);
    }
}

void Note4StatusBar::DrawWifi(Note4Canvas& canvas, int x, int y,
                              WifiIconState wifi) {
    const uint32_t* mask = note4_icons::kWifiOff;
    switch (wifi) {
        case WifiIconState::kSignalStrong:
            mask = note4_icons::kWifiStrong;
            break;
        case WifiIconState::kSignalMedium:
            mask = note4_icons::kWifiMedium;
            break;
        case WifiIconState::kSignalWeak:
            mask = note4_icons::kWifiWeak;
            break;
        case WifiIconState::kConnecting:
            mask = note4_icons::kWifiConnecting;
            break;
        case WifiIconState::kOff:
        default:
            mask = note4_icons::kWifiOff;
            break;
    }
    canvas.DrawMask32(x, y, note4_icons::kWifiWidth, note4_icons::kWifiHeight,
                      mask, true);
}

void Note4StatusBar::DrawBle(Note4Canvas& canvas, int x, int y,
                             BleIconState ble) {
    const uint32_t* mask = note4_icons::kBleOff;
    switch (ble) {
        case BleIconState::kConnected:
            mask = note4_icons::kBleConnected;
            break;
        case BleIconState::kAdvertising:
            mask = note4_icons::kBleAdvertising;
            break;
        case BleIconState::kOff:
        default:
            mask = note4_icons::kBleOff;
            break;
    }
    canvas.DrawMask32(x, y, note4_icons::kBleWidth, note4_icons::kBleHeight,
                      mask, true);
}

void Note4StatusBar::DrawPageDots(Note4Canvas& canvas, int x, int cy,
                                  uint8_t current_page, uint8_t page_count) {
    for (uint8_t i = 0; i < page_count; ++i) {
        const int cx = x + static_cast<int>(i) * 9 + 2;
        if (i == current_page) {
            canvas.FillRect(cx - 1, cy - 2, 3, 5, true);
            canvas.FillRect(cx - 2, cy - 1, 5, 3, true);
        } else {
            canvas.Circle(cx, cy, 2, true);
        }
    }
}
