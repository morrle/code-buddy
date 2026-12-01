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
    const int total_budget_ms = timeout_ms > 0 ? timeout_ms : 10000;
    const int64_t deadline_us =
        esp_timer_get_time() + static_cast<int64_t>(total_budget_ms) * 1000LL;
    const int primary_ms = std::max(2000, (total_budget_ms * 2) / 3);

    Note4QuoteSnapshot fresh = {};
    if (TryFetchHitokoto(&fresh, primary_ms)) {
        *out_quote = fresh;
        ESP_LOGI(kTag, "synced quote from Hitokoto: %s (%s)",
                 fresh.text, fresh.author);
        return ESP_OK;
    }
    const int remaining_ms = static_cast<int>(
        (deadline_us - esp_timer_get_time()) / 1000LL);
    if (remaining_ms >= 1000 && TryFetchJinrishici(&fresh, remaining_ms)) {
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

}  // namespace note4_quote
