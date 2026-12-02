#include "note4_cli_mdns.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <vector>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/idf_additions.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

namespace {

constexpr char kTag[] = "note4_mdns";
constexpr uint16_t kMdnsPort = 5353;
constexpr char kMdnsGroup[] = "224.0.0.251";
constexpr uint16_t kTypeA = 1;
constexpr uint16_t kTypePtr = 12;
constexpr uint16_t kTypeTxt = 16;
constexpr uint16_t kTypeSrv = 33;
constexpr uint16_t kTypeAny = 255;
constexpr uint16_t kClassIn = 1;
constexpr uint16_t kClassInFlush = 0x8001;
constexpr uint32_t kDefaultTtl = 120;

void AppendU16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void AppendU32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void AppendLabel(std::vector<uint8_t>& out, const std::string& label) {
    const size_t n = std::min<size_t>(label.size(), 63);
    out.push_back(static_cast<uint8_t>(n));
    out.insert(out.end(), label.begin(), label.begin() + n);
}

void AppendDnsName(std::vector<uint8_t>& out,
                   const std::vector<std::string>& labels) {
    for (const auto& l : labels) {
        if (!l.empty()) {
            AppendLabel(out, l);
        }
    }
    out.push_back(0);
}

// Parse a DNS name (handling RFC 1035 compression pointers) into lowercase dotted form.
bool ParseDnsName(const uint8_t* pkt, size_t len, size_t* offset,
                  std::string* out_name) {
    if (pkt == nullptr || offset == nullptr || out_name == nullptr) {
        return false;
    }
    out_name->clear();
    size_t pos = *offset;
    bool jumped = false;
    int jumps = 0;

    while (pos < len) {
        const uint8_t b = pkt[pos];
        if (b == 0) {
            if (!jumped) {
                *offset = pos + 1;
            }
            return true;
        }
        if ((b & 0xC0) == 0xC0) {
            if (pos + 1 >= len || ++jumps > 10) {
                return false;
            }
            const size_t ptr =
                (static_cast<size_t>(b & 0x3F) << 8) | pkt[pos + 1];
            if (ptr >= len) {
                return false;
            }
            if (!jumped) {
                *offset = pos + 2;
                jumped = true;
            }
            pos = ptr;
            continue;
        }
        if ((b & 0xC0) != 0 || pos + 1 + b > len) {
            return false;
        }
        if (!out_name->empty()) {
            out_name->push_back('.');
        }
        for (uint8_t i = 0; i < b; ++i) {
            out_name->push_back(static_cast<char>(
                std::tolower(static_cast<unsigned char>(pkt[pos + 1 + i]))));
        }
        pos += 1 + b;
    }
    return false;
}

std::string ToLower(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

}  // namespace

Note4CliMdns::~Note4CliMdns() { Stop(); }

esp_err_t Note4CliMdns::Start(const std::string& instance_name,
                              const std::string& host_label,
                              uint16_t port,
                              uint32_t ipv4_addr_net_order,
                              const std::string& fw_version,
                              const std::string& mac_str) {
    if (running_.load(std::memory_order_acquire)) {
        UpdateIp(ipv4_addr_net_order);
        return ESP_OK;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        instance_name_ = instance_name;
        host_label_ = ToLower(host_label);
        port_ = port;
        ipv4_net_ = ipv4_addr_net_order;
        fw_version_ = fw_version;
        mac_str_ = mac_str;
    }

    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s < 0) {
        ESP_LOGW(kTag, "mDNS socket creation failed");
        return ESP_FAIL;
    }

    int reuse = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    struct sockaddr_in bind_addr = {};
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_port = htons(kMdnsPort);
    bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, reinterpret_cast<struct sockaddr*>(&bind_addr),
             sizeof(bind_addr)) < 0) {
        ESP_LOGW(kTag, "mDNS bind(:5353) failed");
        close(s);
        return ESP_FAIL;
    }

    struct ip_mreq mreq = {};
    mreq.imr_multiaddr.s_addr = inet_addr(kMdnsGroup);
    mreq.imr_interface.s_addr = htonl(INADDR_ANY);
    if (setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) < 0) {
        ESP_LOGW(kTag, "mDNS IP_ADD_MEMBERSHIP failed");
    }

    uint8_t ttl = 255;
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    uint8_t loop = 0;
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop));

    struct timeval tv = {};
    tv.tv_sec = 1;
    tv.tv_usec = 0;  // 1s recv timeout balances prompt Stop() and low idle wakeups
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    sock_.store(s, std::memory_order_release);
    running_.store(true, std::memory_order_release);
    task_running_.store(true, std::memory_order_release);
    if (xTaskCreateWithCaps(TaskEntry, "note4_mdns", 4096, this, 3, &task_,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        running_.store(false, std::memory_order_release);
        task_running_.store(false, std::memory_order_release);
        const int fd = sock_.exchange(-1, std::memory_order_acq_rel);
        if (fd >= 0) {
            close(fd);
        }
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(kTag, "mDNS started: %s._codebuddy._tcp.local. (%s.local:%u)",
             instance_name_.c_str(), host_label_.c_str(),
             static_cast<unsigned>(port_));
    return ESP_OK;
}

void Note4CliMdns::UpdateIp(uint32_t ipv4_addr_net_order) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ipv4_net_ = ipv4_addr_net_order;
    }
    if (running_.load(std::memory_order_acquire) &&
        sock_.load(std::memory_order_acquire) >= 0 &&
        ipv4_addr_net_order != 0) {
        SendAnnouncement(kDefaultTtl);
    }
}

void Note4CliMdns::Stop() {
    if (!running_.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    if (sock_.load(std::memory_order_acquire) >= 0) {
        // Send goodbye packet (TTL=0) before closing.
        SendAnnouncement(0);
    }
    for (int i = 0; i < 60 && task_running_.load(std::memory_order_acquire);
         ++i) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (!task_running_.load(std::memory_order_acquire) && task_ != nullptr) {
        vTaskDeleteWithCaps(task_);
        task_ = nullptr;
    }
    std::lock_guard<std::mutex> tx_lock(tx_mutex_);
    const int fd = sock_.exchange(-1, std::memory_order_acq_rel);
    if (fd >= 0) {
        close(fd);
    }
}

void Note4CliMdns::TaskEntry(void* arg) {
    auto* self = static_cast<Note4CliMdns*>(arg);
    self->RunLoop();
    self->task_running_.store(false, std::memory_order_release);
    vTaskSuspend(nullptr);
}

std::vector<uint8_t> Note4CliMdns::BuildResponsePacket(uint32_t ttl_secs,
                                                       bool include_ptr,
                                                       bool include_srv,
                                                       bool include_txt,
                                                       bool include_a) const {
    std::string inst, host, fw, mac;
    uint16_t port = 8080;
    uint32_t ip_net = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        inst = instance_name_;
        host = host_label_;
        port = port_;
        ip_net = ipv4_net_;
        fw = fw_version_;
        mac = mac_str_;
    }

    uint16_t ancount = 0;
    if (include_ptr) ++ancount;
    if (include_srv) ++ancount;
    if (include_txt) ++ancount;
    if (include_a && ip_net != 0) ++ancount;
    if (ancount == 0) {
        return {};
    }

    std::vector<uint8_t> pkt;
    pkt.reserve(384);

    // DNS Header: ID=0, Flags=0x8400 (Response + Authoritative), QD=0, AN=ancount, NS=0, AR=0
    AppendU16(pkt, 0);
    AppendU16(pkt, 0x8400);
    AppendU16(pkt, 0);
    AppendU16(pkt, ancount);
    AppendU16(pkt, 0);
    AppendU16(pkt, 0);

    const std::vector<std::string> svc_labels = {"_codebuddy", "_tcp", "local"};
    const std::vector<std::string> inst_labels = {inst, "_codebuddy", "_tcp", "local"};
    const std::vector<std::string> host_labels = {host, "local"};

    // 1. PTR: _codebuddy._tcp.local -> <inst>._codebuddy._tcp.local
    if (include_ptr) {
        AppendDnsName(pkt, svc_labels);
        AppendU16(pkt, kTypePtr);
        AppendU16(pkt, kClassIn);
        AppendU32(pkt, ttl_secs);
        std::vector<uint8_t> rdata;
        AppendDnsName(rdata, inst_labels);
        AppendU16(pkt, static_cast<uint16_t>(rdata.size()));
        pkt.insert(pkt.end(), rdata.begin(), rdata.end());
    }

    // 2. SRV: <inst>._codebuddy._tcp.local -> priority=0 weight=0 port=<port> target=<host>.local
    if (include_srv) {
        AppendDnsName(pkt, inst_labels);
        AppendU16(pkt, kTypeSrv);
        AppendU16(pkt, kClassInFlush);
        AppendU32(pkt, ttl_secs);
        std::vector<uint8_t> rdata;
        AppendU16(rdata, 0);
        AppendU16(rdata, 0);
        AppendU16(rdata, port);
        AppendDnsName(rdata, host_labels);
        AppendU16(pkt, static_cast<uint16_t>(rdata.size()));
        pkt.insert(pkt.end(), rdata.begin(), rdata.end());
    }

    // 3. TXT: fw=<ver>, mac=<mac>, board=note4
    if (include_txt) {
        AppendDnsName(pkt, inst_labels);
        AppendU16(pkt, kTypeTxt);
        AppendU16(pkt, kClassInFlush);
        AppendU32(pkt, ttl_secs);
        std::vector<uint8_t> rdata;
        const std::string kv1 = "fw=" + fw;
        const std::string kv2 = "mac=" + mac;
        const std::string kv3 = "board=note4";
        for (const std::string& kv : {kv1, kv2, kv3}) {
            const size_t n = std::min<size_t>(kv.size(), 255);
            rdata.push_back(static_cast<uint8_t>(n));
            rdata.insert(rdata.end(), kv.begin(), kv.begin() + n);
        }
        AppendU16(pkt, static_cast<uint16_t>(rdata.size()));
        pkt.insert(pkt.end(), rdata.begin(), rdata.end());
    }

    // 4. A: <host>.local -> IPv4
    if (include_a && ip_net != 0) {
        AppendDnsName(pkt, host_labels);
        AppendU16(pkt, kTypeA);
        AppendU16(pkt, kClassInFlush);
        AppendU32(pkt, ttl_secs);
        AppendU16(pkt, 4);
        const auto* ip_bytes = reinterpret_cast<const uint8_t*>(&ip_net);
        pkt.insert(pkt.end(), ip_bytes, ip_bytes + 4);
    }

    return pkt;
}

void Note4CliMdns::SendAnnouncement(uint32_t ttl_secs) {
    const std::vector<uint8_t> pkt =
        BuildResponsePacket(ttl_secs, true, true, true, true);
    if (pkt.empty()) {
        return;
    }
    std::lock_guard<std::mutex> tx_lock(tx_mutex_);
    const int fd = sock_.load(std::memory_order_acquire);
    if (fd < 0) {
        return;
    }
    struct sockaddr_in dst = {};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(kMdnsPort);
    dst.sin_addr.s_addr = inet_addr(kMdnsGroup);
    sendto(fd, pkt.data(), pkt.size(), 0,
           reinterpret_cast<struct sockaddr*>(&dst), sizeof(dst));
}

void Note4CliMdns::HandlePacket(const uint8_t* pkt, size_t len) {
    if (len < 12) {
        return;
    }
    const uint16_t flags = (static_cast<uint16_t>(pkt[2]) << 8) | pkt[3];
    // Ignore responses (QR bit set).
    if ((flags & 0x8000) != 0) {
        return;
    }
    const uint16_t qdcount = (static_cast<uint16_t>(pkt[4]) << 8) | pkt[5];
    if (qdcount == 0) {
        return;
    }

    std::string inst_lower, host_fqdn;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        inst_lower = ToLower(instance_name_) + "._codebuddy._tcp.local";
        host_fqdn = host_label_ + ".local";
    }
    const std::string svc_fqdn = "_codebuddy._tcp.local";
    const std::string browse_fqdn = "_services._dns-sd._udp.local";

    bool want_ptr = false;
    bool want_srv = false;
    bool want_txt = false;
    bool want_a = false;

    size_t offset = 12;
    for (uint16_t q = 0; q < qdcount && offset < len; ++q) {
        std::string qname;
        if (!ParseDnsName(pkt, len, &offset, &qname) || offset + 4 > len) {
            break;
        }
        const uint16_t qtype =
            (static_cast<uint16_t>(pkt[offset]) << 8) | pkt[offset + 1];
        offset += 4;  // skip qtype + qclass

        if (qname == svc_fqdn && (qtype == kTypePtr || qtype == kTypeAny)) {
            want_ptr = want_srv = want_txt = want_a = true;
        } else if (qname == browse_fqdn &&
                   (qtype == kTypePtr || qtype == kTypeAny)) {
            want_ptr = true;
        } else if (qname == inst_lower) {
            if (qtype == kTypeSrv || qtype == kTypeAny) want_srv = want_a = true;
            if (qtype == kTypeTxt || qtype == kTypeAny) want_txt = true;
        } else if (qname == host_fqdn &&
                   (qtype == kTypeA || qtype == kTypeAny)) {
            want_a = true;
        }
    }

    if (want_ptr || want_srv || want_txt || want_a) {
        const std::vector<uint8_t> resp = BuildResponsePacket(
            kDefaultTtl, want_ptr, want_srv, want_txt, want_a);
        if (!resp.empty()) {
            std::lock_guard<std::mutex> tx_lock(tx_mutex_);
            const int fd = sock_.load(std::memory_order_acquire);
            if (fd >= 0) {
                struct sockaddr_in dst = {};
                dst.sin_family = AF_INET;
                dst.sin_port = htons(kMdnsPort);
                dst.sin_addr.s_addr = inet_addr(kMdnsGroup);
                sendto(fd, resp.data(), resp.size(), 0,
                       reinterpret_cast<struct sockaddr*>(&dst), sizeof(dst));
            }
        }
    }
}

void Note4CliMdns::RunLoop() {
    // Send two initial announcements per RFC 6762.
    SendAnnouncement(kDefaultTtl);
    vTaskDelay(pdMS_TO_TICKS(500));
    if (running_.load(std::memory_order_acquire)) {
        SendAnnouncement(kDefaultTtl);
    }

    uint8_t rx_buf[512];
    int idle_ticks = 0;
    while (running_.load(std::memory_order_acquire)) {
        const int s = sock_.load(std::memory_order_acquire);
        if (s < 0) {
            break;
        }
        const int n = recv(s, rx_buf, sizeof(rx_buf), 0);
        if (n > 0) {
            HandlePacket(rx_buf, static_cast<size_t>(n));
        } else {
            const int err = errno;
            if (err == EBADF) {
                break;
            }
            if (err != EAGAIN && err != EWOULDBLOCK) {
                // Guard against tight CPU spin if network interface goes down.
                vTaskDelay(pdMS_TO_TICKS(250));
                continue;
            }
            // Periodically re-announce every ~45 seconds to keep caches warm.
            if (++idle_ticks >= 45) {
                idle_ticks = 0;
                SendAnnouncement(kDefaultTtl);
            }
        }
    }
}
