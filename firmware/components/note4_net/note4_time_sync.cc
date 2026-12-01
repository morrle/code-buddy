#include "note4_time_sync.h"

#include <sys/time.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_sntp.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "rtc_pcf8563.h"

namespace note4_time {

namespace {

constexpr char kTag[] = "note4_time";
constexpr int kMinValidYear = 2024;

// Parse RFC 7231 HTTP Date header (e.g. "Tue, 01 Dec 2026 06:15:30 GMT") to UTC epoch.
bool ParseHttpDateToUtcEpoch(const char* date_hdr, time_t* out_epoch) {
    if (date_hdr == nullptr || out_epoch == nullptr) {
        return false;
    }
    char dow[8] = {};
    char mon_str[8] = {};
    int day = 0, year = 0, hour = 0, min = 0, sec = 0;
    if (std::sscanf(date_hdr, "%3s, %d %3s %d %d:%d:%d",
                    dow, &day, mon_str, &year, &hour, &min, &sec) != 7) {
        return false;
    }
    if (year < kMinValidYear || year > 2099 || day < 1 || day > 31 ||
        hour < 0 || hour > 23 || min < 0 || min > 59 || sec < 0 || sec > 60) {
        return false;
    }
    static constexpr const char* kMonths[12] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
    };
    int mon = -1;
    for (int i = 0; i < 12; ++i) {
        if (std::strncmp(mon_str, kMonths[i], 3) == 0) {
            mon = i + 1;
            break;
        }
    }
    if (mon < 1) {
        return false;
    }
    // Howard Hinnant civil-to-days UTC calculation (avoids TZ-dependent mktime).
    int y = year - (mon <= 2 ? 1 : 0);
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (mon + (mon > 2 ? -3 : 9)) + 2) / 5 +
                         static_cast<unsigned>(day) - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const int64_t days = era * 146097 + static_cast<int64_t>(doe) - 719468;
    const int64_t epoch =
        days * 86400LL + hour * 3600LL + min * 60LL + sec;
    *out_epoch = static_cast<time_t>(epoch);
    return epoch > 0;
}

bool TrySyncViaHttpDate(int timeout_ms) {
    char date_buf[64] = {};
    esp_http_client_config_t cfg = {};
    cfg.url = "https://api.open-meteo.com/v1/forecast?latitude=23.13&longitude=113.26&current=temperature_2m";
    cfg.method = HTTP_METHOD_HEAD;
    cfg.timeout_ms = std::max(2000, timeout_ms);
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.user_data = date_buf;
    cfg.event_handler = [](esp_http_client_event_t* evt) -> esp_err_t {
        if (evt->event_id == HTTP_EVENT_ON_HEADER && evt->header_key != nullptr &&
            evt->header_value != nullptr && evt->user_data != nullptr &&
            strcasecmp(evt->header_key, "Date") == 0) {
            auto* dst = static_cast<char*>(evt->user_data);
            std::strncpy(dst, evt->header_value, 63);
            dst[63] = '\0';
        }
        return ESP_OK;
    };

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == nullptr) {
        return false;
    }
    const esp_err_t err = esp_http_client_perform(client);
    esp_http_client_cleanup(client);

    if (err != ESP_OK || date_buf[0] == '\0') {
        return false;
    }

    time_t utc_epoch = 0;
    if (!ParseHttpDateToUtcEpoch(date_buf, &utc_epoch)) {
        return false;
    }
    struct timeval tv = {.tv_sec = utc_epoch, .tv_usec = 0};
    settimeofday(&tv, nullptr);
    ESP_LOGI(kTag, "synced system time via HTTPS Date fallback (%s)", date_buf);
    return true;
}

}  // namespace

void InitTimezone() {
    setenv("TZ", "CST-8", 1);
    tzset();
}

bool LoadFromRtc(RtcPcf8563* rtc) {
    if (rtc == nullptr) {
        return false;
    }
    std::tm rtc_tm = {};
    if (!rtc->GetTime(rtc_tm)) {
        ESP_LOGW(kTag, "failed to read time from PCF8563 RTC");
        return false;
    }
    const int year = rtc_tm.tm_year + 1900;
    if (year < kMinValidYear || year > 2099) {
        ESP_LOGW(kTag, "RTC year out of range: %d", year);
        return false;
    }
    rtc_tm.tm_isdst = 0;
    const time_t epoch = std::mktime(&rtc_tm);
    if (epoch <= 0) {
        return false;
    }
    struct timeval tv = {.tv_sec = epoch, .tv_usec = 0};
    settimeofday(&tv, nullptr);
    ESP_LOGI(kTag, "loaded system time from RTC: %04d-%02d-%02d %02d:%02d:%02d",
             year, rtc_tm.tm_mon + 1, rtc_tm.tm_mday, rtc_tm.tm_hour,
             rtc_tm.tm_min, rtc_tm.tm_sec);
    return true;
}

esp_err_t SyncSntpAndSaveRtc(RtcPcf8563* rtc, int timeout_ms) {
    InitTimezone();

    if (esp_sntp_enabled()) {
        esp_sntp_stop();
    }
    sntp_set_sync_status(SNTP_SYNC_STATUS_RESET);
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "ntp.aliyun.com");
    esp_sntp_setservername(1, "cn.pool.ntp.org");
    esp_sntp_setservername(2, "pool.ntp.org");
    esp_sntp_init();

    const int sntp_budget_ms = std::max(2500, (timeout_ms * 2) / 3);
    const int poll_ms = 200;
    int waited = 0;
    bool synced = false;
    while (waited < sntp_budget_ms) {
        if (sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) {
            synced = true;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(poll_ms));
        waited += poll_ms;
    }
    esp_sntp_stop();

    if (!synced) {
        ESP_LOGW(kTag, "SNTP timed out after %d ms; trying HTTPS Date fallback",
                 waited);
        const int http_budget_ms = std::max(2500, timeout_ms - waited);
        synced = TrySyncViaHttpDate(http_budget_ms);
    }

    std::tm now_tm = {};
    if (!synced || !GetLocalTime(&now_tm)) {
        ESP_LOGW(kTag, "network time sync failed (budget=%d ms)", timeout_ms);
        return ESP_ERR_TIMEOUT;
    }

    ESP_LOGI(kTag, "time synced: %04d-%02d-%02d %02d:%02d:%02d",
             now_tm.tm_year + 1900, now_tm.tm_mon + 1, now_tm.tm_mday,
             now_tm.tm_hour, now_tm.tm_min, now_tm.tm_sec);

    if (rtc != nullptr) {
        if (rtc->SetTime(now_tm)) {
            ESP_LOGI(kTag, "saved synced time to PCF8563 RTC");
        } else {
            ESP_LOGW(kTag, "failed to write synced time to PCF8563 RTC");
        }
    }
    return ESP_OK;
}

bool GetLocalTime(std::tm* out_tm) {
    if (out_tm == nullptr) {
        return false;
    }
    const time_t now = std::time(nullptr);
    localtime_r(&now, out_tm);
    return (out_tm->tm_year + 1900) >= kMinValidYear;
}

}  // namespace note4_time
