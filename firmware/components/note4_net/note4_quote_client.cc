#include "note4_quote_client.h"

#include <algorithm>
#include <cstring>
#include <ctime>
#include <string>

#include "cJSON.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "note4_http.h"
#include "nvs.h"

namespace note4_quote {

namespace {

constexpr char kTag[] = "note4_quote";
constexpr char kCacheNamespace[] = "note4_qt";
constexpr char kCacheKey[] = "quote_v2";
constexpr uint32_t kCacheMagic = 0x4E345154U;  // "N4QT"
constexpr uint16_t kCacheVersion = 1;
constexpr size_t kMaxHttpBody = 8192;
constexpr int kMinValidYear = 2024;

struct CachedQuoteBlob {
    uint32_t magic = kCacheMagic;
    uint16_t version = kCacheVersion;
    uint16_t payload_size = sizeof(Note4QuoteSnapshot);
    Note4QuoteSnapshot quote = {};
};

size_t Utf8CharCount(const char* s) {
    size_t count = 0;
    if (s == nullptr) return 0;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s);
         *p != '\0'; ++p) {
        if ((*p & 0xC0U) != 0x80U) {
            ++count;
        }
    }
    return count;
}

bool TryFetchHitokoto(Note4QuoteSnapshot* out, int timeout_ms) {
    // c=i (poetry), c=k (philosophy), c=d (literature), max_length=16 chars.
    constexpr char kUrl[] =
        "https://v1.hitokoto.cn/?c=i&c=k&c=d&max_length=16&encode=json";
    std::string body;
    if (note4_http::Get(kUrl, &body, timeout_ms, kMaxHttpBody) != ESP_OK) {
        return false;
    }

    cJSON* root = cJSON_Parse(body.c_str());
    if (root == nullptr) {
        return false;
    }

    bool ok = false;
    cJSON* text = cJSON_GetObjectItem(root, "hitokoto");
    cJSON* who = cJSON_GetObjectItem(root, "from_who");
    cJSON* from = cJSON_GetObjectItem(root, "from");
    if (cJSON_IsString(text) && text->valuestring[0] != '\0' &&
        Utf8CharCount(text->valuestring) <= 22) {
        std::memset(out->text, 0, sizeof(out->text));
        std::memset(out->author, 0, sizeof(out->author));
        std::strncpy(out->text, text->valuestring, sizeof(out->text) - 1);

        const char* author_src = nullptr;
        if (cJSON_IsString(who) && who->valuestring[0] != '\0' &&
            Utf8CharCount(who->valuestring) <= 8) {
            author_src = who->valuestring;
        } else if (cJSON_IsString(from) && from->valuestring[0] != '\0' &&
                   Utf8CharCount(from->valuestring) <= 8) {
            author_src = from->valuestring;
        }
        if (author_src != nullptr) {
            std::strncpy(out->author, author_src, sizeof(out->author) - 1);
        }
        out->valid = true;
        out->updated_epoch = static_cast<int64_t>(std::time(nullptr));
        ok = true;
    }
    cJSON_Delete(root);
    return ok;
}

bool TryFetchJinrishici(Note4QuoteSnapshot* out, int timeout_ms) {
    constexpr char kUrl[] = "https://v1.jinrishici.com/all.json";
    std::string body;
    if (note4_http::Get(kUrl, &body, timeout_ms, kMaxHttpBody) != ESP_OK) {
        return false;
    }

    cJSON* root = cJSON_Parse(body.c_str());
    if (root == nullptr) {
        return false;
    }

    bool ok = false;
    cJSON* content = cJSON_GetObjectItem(root, "content");
    cJSON* author = cJSON_GetObjectItem(root, "author");
    if (cJSON_IsString(content) && content->valuestring[0] != '\0' &&
        Utf8CharCount(content->valuestring) <= 22) {
        std::memset(out->text, 0, sizeof(out->text));
        std::memset(out->author, 0, sizeof(out->author));
        std::strncpy(out->text, content->valuestring, sizeof(out->text) - 1);
        if (cJSON_IsString(author) && author->valuestring[0] != '\0' &&
            Utf8CharCount(author->valuestring) <= 8) {
            std::strncpy(out->author, author->valuestring,
                         sizeof(out->author) - 1);
        }
        out->valid = true;
        out->updated_epoch = static_cast<int64_t>(std::time(nullptr));
        ok = true;
    }
    cJSON_Delete(root);
    return ok;
}

}  // namespace

esp_err_t FetchOnlineQuote(Note4QuoteSnapshot* out_quote, int timeout_ms) {
    if (out_quote == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    const int total_budget_ms = timeout_ms > 0 ? timeout_ms : 8000;
    const int primary_ms = std::max(4500, std::min(total_budget_ms, 6000));

    Note4QuoteSnapshot fresh = {};
    if (TryFetchHitokoto(&fresh, primary_ms)) {
        *out_quote = fresh;
        ESP_LOGI(kTag, "synced quote from Hitokoto: %s (%s)",
                 fresh.text, fresh.author);
        return ESP_OK;
    }
    if (TryFetchJinrishici(&fresh, 3500)) {
        *out_quote = fresh;
        ESP_LOGI(kTag, "synced quote from Jinrishici: %s (%s)",
                 fresh.text, fresh.author);
        return ESP_OK;
    }
    ESP_LOGW(kTag, "all online quote providers failed");
    return ESP_FAIL;
}

esp_err_t SaveCache(const Note4QuoteSnapshot& quote) {
    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(kCacheNamespace, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    CachedQuoteBlob blob;
    blob.quote = quote;
    err = nvs_set_blob(handle, kCacheKey, &blob, sizeof(blob));
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

esp_err_t LoadCache(Note4QuoteSnapshot* out_quote) {
    if (out_quote == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(kCacheNamespace, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        return err;
    }
    size_t len = sizeof(CachedQuoteBlob);
    CachedQuoteBlob blob = {};
    err = nvs_get_blob(handle, kCacheKey, &blob, &len);
    nvs_close(handle);
    if (err == ESP_OK && len == sizeof(CachedQuoteBlob) &&
        blob.magic == kCacheMagic && blob.version == kCacheVersion &&
        blob.payload_size == sizeof(Note4QuoteSnapshot) &&
        blob.quote.valid && blob.quote.text[0] != '\0') {
        *out_quote = blob.quote;
        return ESP_OK;
    }
    return ESP_ERR_NOT_FOUND;
}

bool IsSystemTimeValid() {
    const time_t now = std::time(nullptr);
    std::tm now_tm = {};
    localtime_r(&now, &now_tm);
    return (now_tm.tm_year + 1900) >= kMinValidYear;
}

bool IsCacheFreshForToday(const Note4QuoteSnapshot& quote) {
    if (!quote.valid || quote.text[0] == '\0' || quote.updated_epoch <= 0) {
        return false;
    }
    const time_t now = std::time(nullptr);
    std::tm now_tm = {};
    localtime_r(&now, &now_tm);
    if ((now_tm.tm_year + 1900) < kMinValidYear) {
        return false;
    }
    const time_t cached_time = static_cast<time_t>(quote.updated_epoch);
    std::tm cached_tm = {};
    localtime_r(&cached_time, &cached_tm);
    if ((cached_tm.tm_year + 1900) < kMinValidYear) {
        return false;
    }
    return cached_tm.tm_year == now_tm.tm_year &&
           cached_tm.tm_yday == now_tm.tm_yday;
}

}  // namespace note4_quote
