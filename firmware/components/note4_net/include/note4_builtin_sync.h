#ifndef NOTE4_BUILTIN_SYNC_H_
#define NOTE4_BUILTIN_SYNC_H_

#include "note4_sync_manager.h"
#include "note4_time_sync.h"

class RtcPcf8563;

// Unified network time sync provider (SNTP + HTTPS Date fallback -> PCF8563 RTC).
class Note4TimeSyncProvider : public Note4SyncProvider {
public:
    explicit Note4TimeSyncProvider(RtcPcf8563* rtc = nullptr) : rtc_(rtc) {}

    void SetRtc(RtcPcf8563* rtc) { rtc_ = rtc; }

    const char* id() const override { return "time"; }
    const char* display_name() const override { return "系统时间"; }

    esp_err_t Sync(const Note4Config& config, int timeout_ms) override {
        (void)config;
        return note4_time::SyncSntpAndSaveRtc(rtc_, timeout_ms);
    }

private:
    RtcPcf8563* rtc_ = nullptr;
};

#endif  // NOTE4_BUILTIN_SYNC_H_
