#include "note4_cli_http.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <unistd.h>
#include <vector>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "note4_cli_log_hub.h"
#include "note4_cli_rpc.h"
#include "note4_plugin_format.h"

namespace {

constexpr char kTag[] = "note4_cli_http";
constexpr size_t kMaxJsonBodyBytes = 16384;
constexpr int kMaxRecvTimeouts = 2;
constexpr int kMaxPendingWsMsgs = 32;

Note4CliHttp* FromReq(httpd_req_t* req) {
    return static_cast<Note4CliHttp*>(req->user_ctx);
}

const char* MapErrorCodeToHttpStatus(const std::string& code) {
    if (code == "INVALID_JSON" || code == "INVALID_ARG" ||
        code == "INVALID_SIZE" || code == "INVALID_SLOT_ZERO" ||
        code == "SLOT_SKIP_FORBIDDEN" || code == "SLOT_OUT_OF_RANGE" ||
        code == "SLOTS_FULL" || code == "LAST_DESKTOP" ||
        code == "CRC_MISMATCH" || code == "INVALID_TEXT_STREAM" ||
        code == "INVALID_SCOPE" || code == "PLUGIN_INSTALL_FAILED") {
        return "400 Bad Request";
    }
    if (code == "PARTITION_NOT_FOUND" || code == "PLUGIN_NOT_FOUND") {
        return "404 Not Found";
    }
    if (code == "NOT_READY") {
        return "503 Service Unavailable";
    }
    return "500 Internal Server Error";
}

bool ReadReqBody(httpd_req_t* req, size_t max_bytes,
                 std::vector<uint8_t>* out_body) {
    if (req == nullptr || out_body == nullptr) return false;
    const size_t total = req->content_len;
    if (total > max_bytes) {
        return false;
    }
    out_body->assign(total, 0);
    size_t received = 0;
    int timeouts = 0;
    while (received < total) {
        const int n = httpd_req_recv(
            req, reinterpret_cast<char*>(out_body->data() + received),
            total - received);
        if (n <= 0) {
            if (n == HTTPD_SOCK_ERR_TIMEOUT) {
                if (++timeouts >= kMaxRecvTimeouts) {
                    return false;
                }
                continue;
            }
            return false;
        }
        timeouts = 0;
        received += static_cast<size_t>(n);
    }
    return true;
}

bool GetQueryParam(httpd_req_t* req, const char* key, std::string* out_val) {
    if (req == nullptr || key == nullptr || out_val == nullptr) return false;
    const size_t qlen = httpd_req_get_url_query_len(req);
    if (qlen == 0) return false;
    std::string query(qlen + 1, '\0');
    if (httpd_req_get_url_query_str(req, query.data(), query.size()) != ESP_OK) {
        return false;
    }
    char val_buf[64] = {};
    if (httpd_query_key_value(query.c_str(), key, val_buf, sizeof(val_buf)) !=
        ESP_OK) {
        return false;
    }
    *out_val = val_buf;
    return true;
}

struct WsAsyncMsg {
    httpd_handle_t hd = nullptr;
    int fd = -1;
    std::string payload;
    std::atomic<int>* pending_counter = nullptr;
};

void WsSendWorkFn(void* arg) {
    std::unique_ptr<WsAsyncMsg> msg(static_cast<WsAsyncMsg*>(arg));
    if (msg->pending_counter != nullptr) {
        msg->pending_counter->fetch_sub(1, std::memory_order_acq_rel);
    }
    if (msg->hd == nullptr || msg->fd < 0 || msg->payload.empty()) {
        return;
    }
    httpd_ws_frame_t pkt = {};
    pkt.payload = reinterpret_cast<uint8_t*>(msg->payload.data());
    pkt.len = msg->payload.size();
    pkt.type = HTTPD_WS_TYPE_TEXT;
    pkt.final = true;
    const esp_err_t err = httpd_ws_send_frame_async(msg->hd, msg->fd, &pkt);
    if (err != ESP_OK) {
        // Socket likely closed; will also be cleaned up by OnCloseSocket.
        ESP_LOGD(kTag, "ws async send fd=%d err=%s", msg->fd,
                 esp_err_to_name(err));
    }
}

std::atomic<Note4CliHttp*> g_http_instance{nullptr};

}  // namespace

Note4CliHttp::Note4CliHttp(Note4CliRpc* rpc, Note4CliLogHub* log_hub)
    : rpc_(rpc), log_hub_(log_hub) {}

Note4CliHttp::~Note4CliHttp() { Stop(); }

esp_err_t Note4CliHttp::Start(uint16_t port) {
    if (server_ != nullptr) {
        return ESP_OK;
    }

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = port;
    cfg.stack_size = 8192;
    cfg.task_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    cfg.max_uri_handlers = 24;
    cfg.max_open_sockets = 5;
    cfg.lru_purge_enable = true;
    cfg.recv_wait_timeout = 5;
    cfg.send_wait_timeout = 5;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    cfg.close_fn = &Note4CliHttp::OnCloseSocket;

    esp_err_t err = httpd_start(&server_, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "httpd_start(:%u) failed: %s",
                 static_cast<unsigned>(port), esp_err_to_name(err));
        server_ = nullptr;
        return err;
    }
    g_http_instance.store(this, std::memory_order_release);

    auto reg = [&](const char* uri, httpd_method_t method,
                   esp_err_t (*handler)(httpd_req_t*), bool is_ws = false) {
        httpd_uri_t u = {};
        u.uri = uri;
        u.method = method;
        u.handler = handler;
        u.user_ctx = this;
        u.is_websocket = is_ws;
        httpd_register_uri_handler(server_, &u);
    };

    reg("/api/v1/session", HTTP_POST, HandleSessionPost);
    reg("/api/v1/info", HTTP_GET, HandleInfoGet);
    reg("/api/v1/desktops", HTTP_GET, HandleDesktopsGet);
    reg("/api/v1/desktops/data", HTTP_POST, HandleDesktopsDataPost);
    reg("/api/v1/desktops", HTTP_POST, HandleDesktopsPost);
    reg("/api/v1/desktops/*", HTTP_DELETE, HandleDesktopsDelete);
    reg("/api/v1/firmware/backup", HTTP_GET, HandleFirmwareBackupGet);
    reg("/api/v1/logs/ws", HTTP_GET, HandleLogsWs, true);
    reg("/api/v1/stream/text", HTTP_POST, HandleStreamTextPost);
    reg("/api/v1/stream/text", HTTP_DELETE, HandleStreamTextDelete);
    reg("/api/v1/power/reboot", HTTP_POST, HandlePowerRebootPost);
    reg("/api/v1/power/shutdown", HTTP_POST, HandlePowerShutdownPost);
    reg("/api/v1/wifi/config", HTTP_POST, HandleWifiConfigPost);
    reg("/api/v1/wifi/config", HTTP_GET, HandleWifiConfigGet);
    reg("/api/v1/wifi/config", HTTP_DELETE, HandleWifiConfigDelete);
    reg("/api/v1/wifi/scan", HTTP_GET, HandleWifiScanGet);
    reg("/api/v1/location", HTTP_POST, HandleLocationPost);
    reg("/api/v1/location", HTTP_GET, HandleLocationGet);
    reg("/api/v1/weather/config", HTTP_POST, HandleWeatherConfigPost);
    reg("/api/v1/weather/config", HTTP_GET, HandleWeatherConfigGet);
    reg("/api/v1/weather/config", HTTP_DELETE, HandleWeatherConfigDelete);
    reg("/api/v1/network/refresh", HTTP_POST, HandleNetworkRefreshPost);

    if (log_hub_ != nullptr) {
        log_sink_id_ = log_hub_->AddSink(
            [this](const std::string& line) { BroadcastLogLine(line); });
    }

    ESP_LOGI(kTag, "HTTP + WebSocket server started on port %u",
             static_cast<unsigned>(port));
    return ESP_OK;
}

void Note4CliHttp::Stop() {
    if (log_hub_ != nullptr && log_sink_id_ != 0) {
        log_hub_->RemoveSink(log_sink_id_);
        log_sink_id_ = 0;
    }
    httpd_handle_t srv = nullptr;
    size_t dropped_clients = 0;
    {
        std::lock_guard<std::mutex> lock(ws_mutex_);
        dropped_clients = ws_clients_.size();
        ws_clients_.clear();
        srv = server_;
        server_ = nullptr;
    }
    if (log_hub_ != nullptr && dropped_clients > 0) {
        log_hub_->SetLiveSubscriberDelta(-static_cast<int>(dropped_clients));
    }
    if (srv != nullptr) {
        httpd_stop(srv);
    }
    pending_ws_msgs_.store(0, std::memory_order_release);
    Note4CliHttp* expected = this;
    g_http_instance.compare_exchange_strong(expected, nullptr,
                                            std::memory_order_acq_rel);
}

void Note4CliHttp::OnCloseSocket(httpd_handle_t hd, int sockfd) {
    (void)hd;
    Note4CliHttp* inst = g_http_instance.load(std::memory_order_acquire);
    if (inst != nullptr) {
        inst->RemoveWsClient(sockfd);
    }
    close(sockfd);
}

void Note4CliHttp::AddWsClient(int fd) {
    bool added = false;
    {
        std::lock_guard<std::mutex> lock(ws_mutex_);
        if (std::find(ws_clients_.begin(), ws_clients_.end(), fd) ==
            ws_clients_.end()) {
            ws_clients_.push_back(fd);
            added = true;
        }
    }
    if (added && log_hub_ != nullptr) {
        log_hub_->SetLiveSubscriberDelta(1);
    }
}

void Note4CliHttp::RemoveWsClient(int fd) {
    size_t removed = 0;
    {
        std::lock_guard<std::mutex> lock(ws_mutex_);
        const size_t before = ws_clients_.size();
        ws_clients_.erase(std::remove(ws_clients_.begin(), ws_clients_.end(), fd),
                          ws_clients_.end());
        removed = before - ws_clients_.size();
    }
    if (removed > 0 && log_hub_ != nullptr) {
        log_hub_->SetLiveSubscriberDelta(-static_cast<int>(removed));
    }
}

void Note4CliHttp::SendWsTextAsync(int fd, const std::string& text) {
    if (fd < 0 || text.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(ws_mutex_);
    if (server_ == nullptr) {
        return;
    }
    if (pending_ws_msgs_.fetch_add(1, std::memory_order_acq_rel) >=
        kMaxPendingWsMsgs) {
        pending_ws_msgs_.fetch_sub(1, std::memory_order_acq_rel);
        return;
    }
    auto* msg = new (std::nothrow) WsAsyncMsg();
    if (msg == nullptr) {
        pending_ws_msgs_.fetch_sub(1, std::memory_order_acq_rel);
        return;
    }
    msg->hd = server_;
    msg->fd = fd;
    msg->payload = text;
    msg->pending_counter = &pending_ws_msgs_;
    if (httpd_queue_work(server_, WsSendWorkFn, msg) != ESP_OK) {
        pending_ws_msgs_.fetch_sub(1, std::memory_order_acq_rel);
        delete msg;
    }
}

void Note4CliHttp::BroadcastLogLine(const std::string& line) {
    if (line.empty()) {
        return;
    }
    std::vector<int> fds;
    {
        std::lock_guard<std::mutex> lock(ws_mutex_);
        if (server_ == nullptr || ws_clients_.empty()) {
            return;
        }
        fds = ws_clients_;
    }
    for (int fd : fds) {
        SendWsTextAsync(fd, line);
    }
}

esp_err_t Note4CliHttp::SendJsonOk(httpd_req_t* req, cJSON* obj) {
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_status(req, "200 OK");
    char* raw = (obj != nullptr) ? cJSON_PrintUnformatted(obj) : nullptr;
    if (obj != nullptr) {
        cJSON_Delete(obj);
    }
    const esp_err_t err =
        httpd_resp_send(req, raw != nullptr ? raw : "{}", HTTPD_RESP_USE_STRLEN);
    if (raw != nullptr) {
        cJSON_free(raw);
    }
    return err;
}

esp_err_t Note4CliHttp::SendJsonError(httpd_req_t* req,
                                      const char* status_str,
                                      const std::string& code,
                                      const std::string& message) {
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_status(req, status_str);
    cJSON* obj = cJSON_CreateObject();
    cJSON_AddStringToObject(obj, "code",
                            code.empty() ? "ERROR" : code.c_str());
    cJSON_AddStringToObject(obj, "message",
                            message.empty() ? "request failed" : message.c_str());
    char* raw = cJSON_PrintUnformatted(obj);
    cJSON_Delete(obj);
    const esp_err_t err =
        httpd_resp_send(req, raw != nullptr ? raw : "{}", HTTPD_RESP_USE_STRLEN);
    if (raw != nullptr) {
        cJSON_free(raw);
    }
    return err;
}

esp_err_t Note4CliHttp::DispatchJsonPost(httpd_req_t* req, const char* method) {
    auto* self = FromReq(req);
    std::vector<uint8_t> body;
    if (!ReadReqBody(req, kMaxJsonBodyBytes, &body)) {
        return SendJsonError(req, "400 Bad Request", "BODY_TOO_LARGE",
                             "failed to read request body");
    }
    cJSON* params = nullptr;
    if (!body.empty()) {
        std::string s(reinterpret_cast<const char*>(body.data()), body.size());
        params = cJSON_Parse(s.c_str());
        if (params == nullptr || !cJSON_IsObject(params)) {
            if (params != nullptr) cJSON_Delete(params);
            return SendJsonError(req, "400 Bad Request", "INVALID_JSON",
                                 "request body must be a JSON object");
        }
    }

    cJSON* result = nullptr;
    std::string err_code, err_msg;
    const bool ok = self->rpc_->DispatchMethod(
        method, params, Note4CliTransportKind::kWifi, &result, &err_code,
        &err_msg);
    if (params != nullptr) {
        cJSON_Delete(params);
    }
    if (!ok) {
        if (result != nullptr) cJSON_Delete(result);
        return SendJsonError(req, MapErrorCodeToHttpStatus(err_code), err_code,
                             err_msg);
    }
    return SendJsonOk(req, result);
}

esp_err_t Note4CliHttp::DispatchSimpleGetOrDelete(httpd_req_t* req,
                                                  const char* method) {
    auto* self = FromReq(req);
    cJSON* result = nullptr;
    std::string err_code, err_msg;
    const bool ok = self->rpc_->DispatchMethod(
        method, nullptr, Note4CliTransportKind::kWifi, &result, &err_code,
        &err_msg);
    if (!ok) {
        if (result != nullptr) cJSON_Delete(result);
        return SendJsonError(req, MapErrorCodeToHttpStatus(err_code), err_code,
                             err_msg);
    }
    return SendJsonOk(req, result);
}

esp_err_t Note4CliHttp::HandleSessionPost(httpd_req_t* req) {
    return DispatchJsonPost(req, "session.set");
}

esp_err_t Note4CliHttp::HandleInfoGet(httpd_req_t* req) {
    return DispatchSimpleGetOrDelete(req, "system.info");
}

esp_err_t Note4CliHttp::HandleDesktopsGet(httpd_req_t* req) {
    return DispatchSimpleGetOrDelete(req, "desktop.list");
}

esp_err_t Note4CliHttp::HandleDesktopsDataPost(httpd_req_t* req) {
    return DispatchJsonPost(req, "desktop.push_data");
}

esp_err_t Note4CliHttp::HandleDesktopsPost(httpd_req_t* req) {
    auto* self = FromReq(req);
    std::string slot_s, mode_s;
    GetQueryParam(req, "slot", &slot_s);
    GetQueryParam(req, "mode", &mode_s);
    if (mode_s.empty()) {
        mode_s = "append";
    }
    const size_t slot =
        slot_s.empty() ? 0 : static_cast<size_t>(std::strtoul(slot_s.c_str(), nullptr, 10));

    std::vector<uint8_t> body;
    if (!ReadReqBody(req, note4_plugin::kMaxPackageBytes, &body)) {
        return SendJsonError(req, "400 Bad Request", "INVALID_SIZE",
                             "plugin binary too large or read failed");
    }

    bool has_crc = false;
    uint32_t expected_crc = 0;
    char crc_hdr[24] = {};
    if (httpd_req_get_hdr_value_str(req, "X-Plugin-Crc32", crc_hdr,
                                    sizeof(crc_hdr)) == ESP_OK &&
        crc_hdr[0] != '\0') {
        expected_crc =
            static_cast<uint32_t>(std::strtoul(crc_hdr, nullptr, 16));
        has_crc = true;
    }

    cJSON* result = nullptr;
    std::string err_code, err_msg;
    if (!self->rpc_->ImportDesktopBinary(slot, mode_s, body.data(), body.size(),
                                         has_crc, expected_crc, &result,
                                         &err_code, &err_msg)) {
        if (result != nullptr) cJSON_Delete(result);
        return SendJsonError(req, MapErrorCodeToHttpStatus(err_code), err_code,
                             err_msg);
    }
    return SendJsonOk(req, result);
}

esp_err_t Note4CliHttp::HandleDesktopsDelete(httpd_req_t* req) {
    auto* self = FromReq(req);
    const char* prefix = "/api/v1/desktops/";
    const size_t prefix_len = std::strlen(prefix);
    size_t slot = 0;
    if (std::strncmp(req->uri, prefix, prefix_len) == 0) {
        slot = static_cast<size_t>(
            std::strtoul(req->uri + prefix_len, nullptr, 10));
    }

    cJSON* params = cJSON_CreateObject();
    cJSON_AddNumberToObject(params, "slot", static_cast<double>(slot));
    cJSON* result = nullptr;
    std::string err_code, err_msg;
    const bool ok = self->rpc_->DispatchMethod(
        "desktop.remove", params, Note4CliTransportKind::kWifi, &result,
        &err_code, &err_msg);
    cJSON_Delete(params);
    if (!ok) {
        if (result != nullptr) cJSON_Delete(result);
        return SendJsonError(req, MapErrorCodeToHttpStatus(err_code), err_code,
                             err_msg);
    }
    return SendJsonOk(req, result);
}

esp_err_t Note4CliHttp::HandleFirmwareBackupGet(httpd_req_t* req) {
    auto* self = FromReq(req);
    std::string scope = "running";
    GetQueryParam(req, "scope", &scope);
    if (scope.empty()) {
        scope = "running";
    }

    Note4CliBackupTarget target;
    std::string err_code, err_msg;
    if (!self->rpc_->ResolveBackupTarget(scope, &target, &err_code, &err_msg)) {
        return SendJsonError(req, MapErrorCodeToHttpStatus(err_code), err_code,
                             err_msg);
    }

    std::string sha_hex;
    if (self->rpc_->ComputeBackupSha256(target, &sha_hex) != ESP_OK) {
        return SendJsonError(req, "500 Internal Server Error",
                             "FLASH_READ_ERROR", "failed to compute SHA-256");
    }

    // Send raw HTTP/1.1 headers with exact Content-Length + X-Firmware-Sha256 so
    // reqwest gets both total byte length (for progress bar/ETA) and SHA-256 verification.
    char hdr[320] = {};
    const int hdr_len = std::snprintf(
        hdr, sizeof(hdr),
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: application/octet-stream\r\n"
        "Content-Length: %llu\r\n"
        "X-Firmware-Sha256: %s\r\n"
        "Connection: close\r\n\r\n",
        static_cast<unsigned long long>(target.total_bytes), sha_hex.c_str());

    if (httpd_send(req, hdr, hdr_len) < 0) {
        return ESP_FAIL;
    }

    std::vector<uint8_t> buf(4096);
    uint64_t offset = 0;
    size_t iter = 0;
    while (offset < target.total_bytes) {
        const size_t chunk = static_cast<size_t>(
            std::min<uint64_t>(buf.size(), target.total_bytes - offset));
        if (self->rpc_->ReadBackupSlice(target, offset, chunk, buf.data()) !=
            ESP_OK) {
            return ESP_FAIL;
        }
        size_t sent = 0;
        while (sent < chunk) {
            const int n = httpd_send(
                req, reinterpret_cast<const char*>(buf.data() + sent),
                chunk - sent);
            if (n <= 0) {
                return ESP_FAIL;
            }
            sent += static_cast<size_t>(n);
        }
        offset += chunk;
        if ((++iter & 0x0F) == 0) {
            vTaskDelay(1);
        }
    }
    return ESP_OK;
}

esp_err_t Note4CliHttp::HandleLogsWs(httpd_req_t* req) {
    auto* self = FromReq(req);
    const int fd = httpd_req_to_sockfd(req);

    if (req->method == HTTP_GET) {
        // Initial WebSocket handshake: register client and replay recent tail lines.
        self->AddWsClient(fd);
        size_t tail = 50;
        std::string tail_s;
        if (GetQueryParam(req, "tail", &tail_s) && !tail_s.empty()) {
            tail = static_cast<size_t>(std::strtoul(tail_s.c_str(), nullptr, 10));
        }
        if (self->log_hub_ != nullptr && tail > 0) {
            const auto lines = self->log_hub_->GetTailLines(tail);
            std::string batch;
            for (const auto& l : lines) {
                batch.append(l);
                if (batch.size() >= 1024) {
                    self->SendWsTextAsync(fd, batch);
                    batch.clear();
                }
            }
            if (!batch.empty()) {
                self->SendWsTextAsync(fd, batch);
            }
        }
        return ESP_OK;
    }

    httpd_ws_frame_t ws_pkt = {};
    ws_pkt.type = HTTPD_WS_TYPE_TEXT;
    esp_err_t ret = httpd_ws_recv_frame(req, &ws_pkt, 0);
    if (ret != ESP_OK) {
        self->RemoveWsClient(fd);
        return ret;
    }

    std::vector<uint8_t> buf;
    if (ws_pkt.len > 2048) {
        // Reject oversized incoming WS frames cleanly so stream framing never desyncs.
        self->RemoveWsClient(fd);
        return ESP_FAIL;
    }
    if (ws_pkt.len > 0) {
        buf.resize(ws_pkt.len);
        ws_pkt.payload = buf.data();
        ret = httpd_ws_recv_frame(req, &ws_pkt, ws_pkt.len);
        if (ret != ESP_OK) {
            self->RemoveWsClient(fd);
            return ret;
        }
    }

    if (ws_pkt.type == HTTPD_WS_TYPE_CLOSE) {
        self->RemoveWsClient(fd);
    } else if (ws_pkt.type == HTTPD_WS_TYPE_PING) {
        ws_pkt.type = HTTPD_WS_TYPE_PONG;
        httpd_ws_send_frame(req, &ws_pkt);
    }
    return ESP_OK;
}

esp_err_t Note4CliHttp::HandleStreamTextPost(httpd_req_t* req) {
    return DispatchJsonPost(req, "stream.push");
}

esp_err_t Note4CliHttp::HandleStreamTextDelete(httpd_req_t* req) {
    return DispatchSimpleGetOrDelete(req, "stream.clear");
}

esp_err_t Note4CliHttp::HandlePowerRebootPost(httpd_req_t* req) {
    return DispatchJsonPost(req, "power.reboot");
}

esp_err_t Note4CliHttp::HandlePowerShutdownPost(httpd_req_t* req) {
    return DispatchJsonPost(req, "power.shutdown");
}

esp_err_t Note4CliHttp::HandleWifiConfigPost(httpd_req_t* req) {
    return DispatchJsonPost(req, "wifi.config.set");
}

esp_err_t Note4CliHttp::HandleWifiConfigGet(httpd_req_t* req) {
    return DispatchSimpleGetOrDelete(req, "wifi.config.get");
}

esp_err_t Note4CliHttp::HandleWifiConfigDelete(httpd_req_t* req) {
    return DispatchSimpleGetOrDelete(req, "wifi.config.clear");
}

esp_err_t Note4CliHttp::HandleWifiScanGet(httpd_req_t* req) {
    return DispatchSimpleGetOrDelete(req, "wifi.scan");
}

esp_err_t Note4CliHttp::HandleLocationPost(httpd_req_t* req) {
    return DispatchJsonPost(req, "location.set");
}

esp_err_t Note4CliHttp::HandleLocationGet(httpd_req_t* req) {
    return DispatchSimpleGetOrDelete(req, "location.get");
}

esp_err_t Note4CliHttp::HandleWeatherConfigPost(httpd_req_t* req) {
    return DispatchJsonPost(req, "weather.config.set");
}

esp_err_t Note4CliHttp::HandleWeatherConfigGet(httpd_req_t* req) {
    return DispatchSimpleGetOrDelete(req, "weather.config.get");
}

esp_err_t Note4CliHttp::HandleWeatherConfigDelete(httpd_req_t* req) {
    return DispatchSimpleGetOrDelete(req, "weather.config.clear");
}

esp_err_t Note4CliHttp::HandleNetworkRefreshPost(httpd_req_t* req) {
    return DispatchJsonPost(req, "network.refresh");
}
