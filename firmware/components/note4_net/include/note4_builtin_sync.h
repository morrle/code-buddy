#ifndef NOTE4_BUILTIN_SYNC_H_
#define NOTE4_BUILTIN_SYNC_H_

#include "note4_data_types.h"
#include "note4_quote_client.h"
#include "note4_sync_manager.h"
#include "note4_time_sync.h"
#include "note4_weather_client.h"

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

class Note4WeatherSyncProvider : public Note4SyncProvider {
public:
    explicit Note4WeatherSyncProvider(Note4WeatherSnapshot* target)
        : target_(target) {}

    const char* id() const override { return "weather"; }
    const char* display_name() const override { return "天气与空气质量"; }

    bool ShouldSync(const Note4Config& config) const override {
        return (config.visible_pages_mask & 0x01U) != 0;
    }

    esp_err_t Sync(const Note4Config& config, int timeout_ms) override {
        if (target_ == nullptr) {
            return ESP_ERR_INVALID_STATE;
        }
        esp_err_t err = note4_weather::FetchOpenMeteo(
            config.latitude, config.longitude, target_, timeout_ms);
        if (err == ESP_OK) {
            note4_weather::SaveCache(*target_);
        }
        return err;
    }

private:
    Note4WeatherSnapshot* target_ = nullptr;
};

class Note4QuoteSyncProvider : public Note4SyncProvider {
public:
    explicit Note4QuoteSyncProvider(Note4QuoteSnapshot* target)
        : target_(target) {}

    const char* id() const override { return "daily_quote"; }
    const char* display_name() const override { return "今日谨言"; }

    bool ShouldSync(const Note4Config& config) const override {
        return (config.visible_pages_mask & 0x01U) != 0;
    }

    esp_err_t Sync(const Note4Config& config, int timeout_ms) override {
        (void)config;
        if (target_ == nullptr) {
            return ESP_ERR_INVALID_STATE;
        }
        esp_err_t err = note4_quote::FetchOnlineQuote(target_, timeout_ms);
        if (err == ESP_OK) {
            note4_quote::SaveCache(*target_);
        }
        return err;
    }

private:
    Note4QuoteSnapshot* target_ = nullptr;
};

#endif  // NOTE4_BUILTIN_SYNC_H_
