#ifndef NOTE4_CLI_MDNS_H_
#define NOTE4_CLI_MDNS_H_

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// Lightweight, zero-dependency RFC 6762 / RFC 6763 mDNS responder advertising
// `_codebuddy._tcp.local.` with PTR, SRV, TXT (`fw`, `mac`, `board`), and A records.
class Note4CliMdns {
public:
    Note4CliMdns() = default;
    ~Note4CliMdns();

    esp_err_t Start(const std::string& instance_name,
                    const std::string& host_label,
                    uint16_t port,
                    uint32_t ipv4_addr_net_order,
                    const std::string& fw_version,
                    const std::string& mac_str);
    void UpdateIp(uint32_t ipv4_addr_net_order);
    void Stop();

private:
    static void TaskEntry(void* arg);
    void RunLoop();
    void SendAnnouncement(uint32_t ttl_secs);
    void HandlePacket(const uint8_t* pkt, size_t len);
    std::vector<uint8_t> BuildResponsePacket(uint32_t ttl_secs,
                                             bool include_ptr,
                                             bool include_srv,
                                             bool include_txt,
                                             bool include_a) const;

    mutable std::mutex mutex_;
    mutable std::mutex tx_mutex_;
    std::atomic<bool> running_{false};
    std::atomic<bool> task_running_{false};
    TaskHandle_t task_ = nullptr;
    std::atomic<int> sock_{-1};

    std::string instance_name_;  // e.g. "code-buddy-A1B2"
    std::string host_label_;     // e.g. "code-buddy-a1b2"
    uint16_t port_ = 8080;
    uint32_t ipv4_net_ = 0;
    std::string fw_version_;
    std::string mac_str_;
};

#endif  // NOTE4_CLI_MDNS_H_
