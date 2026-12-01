#ifndef NOTE4_STATUS_BAR_ICONS_H_
#define NOTE4_STATUS_BAR_ICONS_H_

#include <cstdint>

namespace note4_icons {

// High-contrast 1bpp status bar icons tailored for 400x300 e-paper (Style 3):
// - Wi-Fi: 18x15 zero-aliasing vertical signal bars
// - BLE:   25x15 rounded pill badge ("BLE")
// Each row is MSB-aligned in its low `kWidth` bits: bit (kWidth - 1 - x) is col x.

// -----------------------------------------------------------------------------
// Wi-Fi Signal Bars (18 x 15)
// -----------------------------------------------------------------------------
inline constexpr int kWifiWidth = 18;
inline constexpr int kWifiHeight = 15;

inline constexpr uint32_t kWifiStrong[kWifiHeight] = {
    0x00000, 0x0001E, 0x0001E, 0x0001E, 0x0001E,
    0x0079E, 0x0079E, 0x0079E, 0x0079E, 0x1E79E,
    0x1E79E, 0x1E79E, 0x1E79E, 0x1E79E, 0x1E79E,
};

inline constexpr uint32_t kWifiMedium[kWifiHeight] = {
    0x00000, 0x0001E, 0x00012, 0x00012, 0x00012,
    0x00792, 0x00792, 0x00792, 0x00792, 0x1E792,
    0x1E792, 0x1E792, 0x1E792, 0x1E792, 0x1E79E,
};

inline constexpr uint32_t kWifiWeak[kWifiHeight] = {
    0x00000, 0x0001E, 0x00012, 0x00012, 0x00012,
    0x00792, 0x00492, 0x00492, 0x00492, 0x1E492,
    0x1E492, 0x1E492, 0x1E492, 0x1E492, 0x1E79E,
};

inline constexpr uint32_t kWifiConnecting[kWifiHeight] = {
    0x00000, 0x0001E, 0x00012, 0x00012, 0x00012,
    0x00792, 0x00492, 0x00492, 0x00492, 0x1E492,
    0x12492, 0x12492, 0x12492, 0x12492, 0x1E79E,
};

inline constexpr uint32_t kWifiOff[kWifiHeight] = {
    0x0C000, 0x0601E, 0x03012, 0x01812, 0x00C12,
    0x00692, 0x00312, 0x00592, 0x004D2, 0x1E462,
    0x124B2, 0x1249A, 0x1248C, 0x12496, 0x1E79B,
};

// -----------------------------------------------------------------------------
// BLE Rounded Pill Badge (25 x 15)
// -----------------------------------------------------------------------------
inline constexpr int kBleWidth = 25;
inline constexpr int kBleHeight = 15;

inline constexpr uint32_t kBleConnected[kBleHeight] = {
    0x0FFFFFE, 0x1FFFFFF, 0x1FFFFFF, 0x1FFFFFF, 0x1C3BF07,
    0x1DDBF7F, 0x1DDBF7F, 0x1C3BF0F, 0x1DDBF7F, 0x1DDBF7F,
    0x1C38307, 0x1FFFFFF, 0x1FFFFFF, 0x1FFFFFF, 0x0FFFFFE,
};

inline constexpr uint32_t kBleAdvertising[kBleHeight] = {
    0x0FFFFFE, 0x1800003, 0x1000001, 0x1000001, 0x13C40F9,
    0x1224081, 0x1224081, 0x13C40F1, 0x1224081, 0x1224081,
    0x13C7CF9, 0x1000001, 0x1000001, 0x1800003, 0x0FFFFFE,
};

inline constexpr uint32_t kBleOff[kBleHeight] = {
    0x0E739CE, 0x1000001, 0x1000001, 0x0000000, 0x03C40F8,
    0x1224081, 0x1224081, 0x07FFFFC, 0x0224080, 0x1224081,
    0x13C7CF9, 0x0000000, 0x0000000, 0x1000001, 0x0E739CE,
};

// -----------------------------------------------------------------------------
// CLI Connected Terminal Badge ">_" (20 x 15)
// -----------------------------------------------------------------------------
inline constexpr int kCliWidth = 20;
inline constexpr int kCliHeight = 15;

inline constexpr uint32_t kCliConnected[kCliHeight] = {
    0x7FFFE, 0xFFFFF, 0xFFFFF, 0xFFFFF, 0xF3FFF,
    0xF9FFF, 0xFCFFF, 0xFE7FF, 0xFCFFF, 0xF9E0F,
    0xF3E0F, 0xFFFFF, 0xFFFFF, 0xFFFFF, 0x7FFFE,
};

// -----------------------------------------------------------------------------
// Battery Charging Lightning Bolt (9 x 10)
// Drawn centered inside the 23x12 battery capsule with a 1px white halo.
// -----------------------------------------------------------------------------
inline constexpr int kBoltWidth = 9;
inline constexpr int kBoltHeight = 10;

inline constexpr uint32_t kChargingBolt[kBoltHeight] = {
    0x008, 0x018, 0x030, 0x060, 0x0FC,
    0x0FC, 0x018, 0x030, 0x060, 0x040,
};

}  // namespace note4_icons

#endif  // NOTE4_STATUS_BAR_ICONS_H_
