#ifndef NOTE4_TIME_SYNC_H_
#define NOTE4_TIME_SYNC_H_

#include <ctime>

#include "esp_err.h"

class RtcPcf8563;

namespace note4_time {

// Configure local timezone to Asia/Shanghai (UTC+8).
void InitTimezone();

// Load time from PCF8563 RTC into system clock. Returns true if valid (>= 2024).
bool LoadFromRtc(RtcPcf8563* rtc);

// Synchronize system time via SNTP (with HTTPS Date header fallback if UDP 123
// is blocked) and persist back into PCF8563 RTC.
esp_err_t SyncSntpAndSaveRtc(RtcPcf8563* rtc, int timeout_ms = 5000);

// Read current local time from system clock. Returns true if valid (>= 2024).
bool GetLocalTime(std::tm* out_tm);

}  // namespace note4_time

#endif  // NOTE4_TIME_SYNC_H_
