#ifndef NOTE4_CLI_HTTP_H_
#define NOTE4_CLI_HTTP_H_

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "cJSON.h"
#include "esp_err.h"
#include "esp_http_server.h"

class Note4CliLogHub;
class Note4CliRpc;

// Wi-Fi HTTP REST + WebSocket server (/api/v1/*) on default port 8080.
class Note4CliHttp {
public:
    Note4CliHttp(Note4CliRpc* rpc, Note4CliLogHub* log_hub);
    ~Note4CliHttp();

    esp_err_t Start(uint16_t port = 8080);
    void Stop();
    bool IsRunning() const { return server_ != nullptr; }

private:
    static esp_err_t HandleSessionPost(httpd_req_t* req);
    static esp_err_t HandleInfoGet(httpd_req_t* req);
    static esp_err_t HandleDesktopsGet(httpd_req_t* req);
    static esp_err_t HandleDesktopsPost(httpd_req_t* req);
    static esp_err_t HandleDesktopsDataPost(httpd_req_t* req);
    static esp_err_t HandleDesktopsDelete(httpd_req_t* req);
    static esp_err_t HandleFirmwareBackupGet(httpd_req_t* req);
    static esp_err_t HandleLogsWs(httpd_req_t* req);
    static esp_err_t HandleStreamTextPost(httpd_req_t* req);
    static esp_err_t HandleStreamTextDelete(httpd_req_t* req);
    static esp_err_t HandlePowerRebootPost(httpd_req_t* req);
    static esp_err_t HandlePowerShutdownPost(httpd_req_t* req);
    static esp_err_t HandleWifiConfigPost(httpd_req_t* req);
    static esp_err_t HandleWifiConfigGet(httpd_req_t* req);
    static esp_err_t HandleWifiConfigDelete(httpd_req_t* req);
    static esp_err_t HandleWifiScanGet(httpd_req_t* req);
    static esp_err_t HandleLocationPost(httpd_req_t* req);
    static esp_err_t HandleLocationGet(httpd_req_t* req);
    static esp_err_t HandleWeatherConfigPost(httpd_req_t* req);
    static esp_err_t HandleWeatherConfigGet(httpd_req_t* req);
    static esp_err_t HandleWeatherConfigDelete(httpd_req_t* req);
    static esp_err_t HandleNetworkRefreshPost(httpd_req_t* req);
    static void OnCloseSocket(httpd_handle_t hd, int sockfd);

    static esp_err_t DispatchJsonPost(httpd_req_t* req, const char* method);
    static esp_err_t DispatchSimpleGetOrDelete(httpd_req_t* req,
                                               const char* method);
    static esp_err_t SendJsonOk(httpd_req_t* req, cJSON* obj);
    static esp_err_t SendJsonError(httpd_req_t* req,
                                   const char* status_str,
                                   const std::string& code,
                                   const std::string& message);

    void AddWsClient(int fd);
    void RemoveWsClient(int fd);
    void BroadcastLogLine(const std::string& line);
    void SendWsTextAsync(int fd, const std::string& text);

    Note4CliRpc* rpc_ = nullptr;
    Note4CliLogHub* log_hub_ = nullptr;
    httpd_handle_t server_ = nullptr;
    uint32_t log_sink_id_ = 0;

    mutable std::mutex ws_mutex_;
    std::vector<int> ws_clients_;
    std::atomic<int> pending_ws_msgs_{0};
};

#endif  // NOTE4_CLI_HTTP_H_
