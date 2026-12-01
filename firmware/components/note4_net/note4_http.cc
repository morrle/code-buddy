#include "note4_http.h"

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"

namespace note4_http {

namespace {

constexpr char kTag[] = "note4_http";

struct ResponseCollector {
    std::string* body = nullptr;
    size_t max_bytes = 16384;
    bool overflow = false;
};

}  // namespace

esp_err_t Get(const char* url, std::string* out_body, int timeout_ms,
              size_t max_body_bytes) {
    if (url == nullptr || url[0] == '\0' || out_body == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    out_body->clear();

    ResponseCollector collector = {out_body, max_body_bytes, false};
    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.timeout_ms = timeout_ms > 0 ? timeout_ms : 10000;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.buffer_size = 2048;
    cfg.buffer_size_tx = 1024;
    cfg.user_data = &collector;
    cfg.event_handler = [](esp_http_client_event_t* evt) -> esp_err_t {
        if (evt->event_id == HTTP_EVENT_ON_DATA && evt->user_data != nullptr &&
            evt->data != nullptr && evt->data_len > 0) {
            auto* c = static_cast<ResponseCollector*>(evt->user_data);
            if (c->body != nullptr) {
                if (c->body->size() + static_cast<size_t>(evt->data_len) >
                    c->max_bytes) {
                    c->overflow = true;
                    return ESP_FAIL;
                }
                c->body->append(static_cast<const char*>(evt->data),
                                static_cast<size_t>(evt->data_len));
            }
        }
        return ESP_OK;
    };

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == nullptr) {
        return ESP_ERR_NO_MEM;
    }

    const esp_err_t err = esp_http_client_perform(client);
    const int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    if (collector.overflow) {
        ESP_LOGW(kTag, "HTTP GET response exceeded %u bytes (%s)",
                 static_cast<unsigned>(max_body_bytes), url);
        out_body->clear();
        return ESP_ERR_INVALID_SIZE;
    }
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "HTTP GET failed (%s): %s", url, esp_err_to_name(err));
        return err;
    }
    if (status != 200) {
        ESP_LOGW(kTag, "HTTP GET unexpected status %d for %s", status, url);
        return ESP_FAIL;
    }
    return ESP_OK;
}

}  // namespace note4_http
