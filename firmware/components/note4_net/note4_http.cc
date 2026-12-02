#include "note4_http.h"

#include <cstdint>
#include <cstring>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "miniz.h"

namespace note4_http {

namespace {

constexpr char kTag[] = "note4_http";

struct ResponseCollector {
    std::string* body = nullptr;
    size_t max_bytes = 16384;
    bool overflow = false;
};

// Transparently inflate gzip-compressed HTTP bodies (e.g. QWeather responses)
// using ESP32-S3 ROM miniz into a PSRAM buffer.
bool TryGunzipInPlace(std::string* body, size_t max_out_bytes) {
    if (body == nullptr || body->size() < 18) {
        return true;
    }
    const auto* src = reinterpret_cast<const uint8_t*>(body->data());
    if (src[0] != 0x1F || src[1] != 0x8B || src[2] != 0x08) {
        return true;  // Not gzip-compressed
    }

    const uint8_t flg = src[3];
    size_t pos = 10;
    const size_t n = body->size();
    if (flg & 0x04) {  // FEXTRA
        if (pos + 2 > n) return false;
        const size_t xlen =
            static_cast<size_t>(src[pos]) | (static_cast<size_t>(src[pos + 1]) << 8);
        pos += 2 + xlen;
    }
    if (flg & 0x08) {  // FNAME
        while (pos < n && src[pos] != 0) ++pos;
        if (pos < n) ++pos;
    }
    if (flg & 0x10) {  // FCOMMENT
        while (pos < n && src[pos] != 0) ++pos;
        if (pos < n) ++pos;
    }
    if (flg & 0x02) {  // FHCRC
        pos += 2;
    }
    if (pos >= n - 8) {
        return false;
    }

    const size_t raw_len = (n - 8) - pos;
    const size_t out_cap = std::max<size_t>(max_out_bytes, 16384);
    auto* out_buf = static_cast<char*>(heap_caps_malloc_prefer(
        out_cap, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_8BIT));
    auto* decomp = static_cast<tinfl_decompressor*>(heap_caps_malloc_prefer(
        sizeof(tinfl_decompressor), 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
        MALLOC_CAP_8BIT));
    if (out_buf == nullptr || decomp == nullptr) {
        if (out_buf != nullptr) heap_caps_free(out_buf);
        if (decomp != nullptr) heap_caps_free(decomp);
        return false;
    }

    tinfl_init(decomp);
    size_t in_bytes = raw_len;
    size_t out_bytes = out_cap;
    const tinfl_status st = tinfl_decompress(
        decomp, src + pos, &in_bytes, reinterpret_cast<mz_uint8*>(out_buf),
        reinterpret_cast<mz_uint8*>(out_buf), &out_bytes,
        TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    heap_caps_free(decomp);
    if (st != TINFL_STATUS_DONE) {
        heap_caps_free(out_buf);
        ESP_LOGW(kTag, "gzip decompression failed (status=%d, compressed=%u bytes)",
                 static_cast<int>(st), static_cast<unsigned>(n));
        return false;
    }

    body->assign(out_buf, out_bytes);
    heap_caps_free(out_buf);
    return true;
}

}  // namespace

esp_err_t Get(const char* url, std::string* out_body, int timeout_ms,
              size_t max_body_bytes, const char* bearer_token) {
    if (url == nullptr || url[0] == '\0' || out_body == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    out_body->clear();

    ResponseCollector collector = {out_body, max_body_bytes, false};
    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.timeout_ms = timeout_ms > 0 ? timeout_ms : 10000;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.buffer_size = 4096;  // >=4KB routes RX buffer to 8MB PSRAM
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
    if (bearer_token != nullptr && bearer_token[0] != '\0') {
        std::string auth_hdr = std::string("Bearer ") + bearer_token;
        esp_http_client_set_header(client, "Authorization", auth_hdr.c_str());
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
    if (!TryGunzipInPlace(out_body, max_body_bytes)) {
        out_body->clear();
        return ESP_ERR_INVALID_RESPONSE;
    }
    return ESP_OK;
}

}  // namespace note4_http
