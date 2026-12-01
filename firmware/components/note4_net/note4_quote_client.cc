#include "note4_quote_client.h"

#include <cstring>
#include <ctime>
#include <string>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "nvs.h"

namespace note4_quote {

namespace {

constexpr char kTag[] = "note4_quote";
constexpr char kCacheNamespace[] = "note4_qt";
constexpr char kCacheKey[] = "quote_v1";
constexpr size_t kMaxHttpBody = 8192;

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

esp_err_t HttpGet(const char* url, std::string* out_body, int timeout_ms) {
    out_body->clear();
    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.timeout_ms = timeout_ms > 0 ? timeout_ms : 10000;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.buffer_size = 2048;
    cfg.buffer_size_tx = 512;
    cfg.event_handler = [](esp_http_client_event_t* evt) -> esp_err_t {
        if (evt->event_id == HTTP_EVENT_ON_DATA && evt->user_data != nullptr &&
            evt->data != nullptr && evt->data_len > 0) {
            auto* body = static_cast<std::string*>(evt->user_data);
            if (body->size() + static_cast<size_t>(evt->data_len) <= kMaxHttpBody) {
                body->append(static_cast<const char*>(evt->data),
                             static_cast<size_t>(evt->data_len));
            }
        }
        return ESP_OK;
    };
    cfg.user_data = out_body;

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = esp_http_client_perform(client);
    const int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "HTTP GET failed (%s): %s", url, esp_err_to_name(err));
        return err;
    }
    return (status == 200) ? ESP_OK : ESP_FAIL;
}

bool TryFetchHitokoto(Note4QuoteSnapshot* out, int timeout_ms) {
    // c=i (poetry), c=k (philosophy), c=d (literature), max_length=16 chars.
    constexpr char kUrl[] =
        "https://v1.hitokoto.cn/?c=i&c=k&c=d&max_length=16&encode=json";
    std::string body;
    if (HttpGet(kUrl, &body, timeout_ms) != ESP_OK) {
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
    if (HttpGet(kUrl, &body, timeout_ms) != ESP_OK) {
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
    Note4QuoteSnapshot fresh = {};
    if (TryFetchHitokoto(&fresh, timeout_ms)) {
        *out_quote = fresh;
        ESP_LOGI(kTag, "synced quote from Hitokoto: %s (%s)",
                 fresh.text, fresh.author);
        return ESP_OK;
    }
    if (TryFetchJinrishici(&fresh, timeout_ms)) {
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
    err = nvs_set_blob(handle, kCacheKey, &quote, sizeof(quote));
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
    size_t len = sizeof(Note4QuoteSnapshot);
    Note4QuoteSnapshot cached = {};
    err = nvs_get_blob(handle, kCacheKey, &cached, &len);
    nvs_close(handle);
    if (err == ESP_OK && len == sizeof(Note4QuoteSnapshot) && cached.valid &&
        cached.text[0] != '\0') {
        *out_quote = cached;
        return ESP_OK;
    }
    return ESP_ERR_NOT_FOUND;
}

}  // namespace note4_quote
