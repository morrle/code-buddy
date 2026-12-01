#ifndef NOTE4_CLI_RPC_H_
#define NOTE4_CLI_RPC_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "cJSON.h"
#include "esp_err.h"
#include "esp_partition.h"
#include "note4_cli_server.h"

enum class Note4CliTransportKind : uint8_t {
    kUsb = 0,
    kWifi = 1,
    kBle = 2,
};

struct Note4CliBackupTarget {
    std::string scope;
    bool is_full_flash = false;
    const esp_partition_t* partition = nullptr;
    uint64_t total_bytes = 0;
};

struct Note4CliBleStatus {
    bool enabled = false;
    bool connected = false;
    std::string name;
};

class Note4CliRpc {
public:
    explicit Note4CliRpc(Note4CliHostCallbacks host);

    void SetBleStatusCallback(std::function<Note4CliBleStatus()> cb) {
        ble_status_cb_ = std::move(cb);
    }

    void SetLogSubscribeCallback(std::function<void(bool enabled, size_t tail)> cb) {
        log_subscribe_cb_ = std::move(cb);
    }

    // Parse a full JSON-RPC request envelope (`{"id":...,"method":...,"params":...}`)
    // and return a serialized JSON-RPC response envelope (`{"id":...,"ok":...}`).
    std::string HandleRpcEnvelope(const std::string& req_json,
                                  Note4CliTransportKind transport);

    // Direct method dispatch used by both RPC transports (USB/BLE) and HTTP REST.
    // On success returns true and populates *out_result (caller frees with cJSON_Delete).
    // On failure returns false and populates *out_err_code and *out_err_msg.
    bool DispatchMethod(const std::string& method,
                        const cJSON* params,
                        Note4CliTransportKind transport,
                        cJSON** out_result,
                        std::string* out_err_code,
                        std::string* out_err_msg);

    // Direct binary desktop upload used by both desktop.upload.commit and HTTP POST /api/v1/desktops.
    bool ImportDesktopBinary(size_t slot_1based,
                             const std::string& mode,
                             const uint8_t* data,
                             size_t len,
                             bool has_crc32,
                             uint32_t expected_crc32,
                             cJSON** out_result,
                             std::string* out_err_code,
                             std::string* out_err_msg);

    // Backup partition helpers shared by RPC firmware.backup.* and HTTP GET /api/v1/firmware/backup.
    bool ResolveBackupTarget(const std::string& scope,
                             Note4CliBackupTarget* out_target,
                             std::string* out_err_code,
                             std::string* out_err_msg) const;
    esp_err_t ReadBackupSlice(const Note4CliBackupTarget& target,
                              uint64_t offset,
                              size_t len,
                              uint8_t* dst) const;
    esp_err_t ComputeBackupSha256(const Note4CliBackupTarget& target,
                                  std::string* out_hex) const;

    // Convenience helper to push text directly (used by BLE STREAM_RX fast path).
    bool HandleStreamPushJson(const std::string& json_payload,
                              std::string* out_err_code,
                              std::string* out_err_msg);

private:
    struct UploadStaging {
        bool active = false;
        int64_t updated_at_us = 0;
        std::string transfer_id;
        size_t slot_1based = 0;
        std::string mode;
        size_t expected_size = 0;
        uint32_t expected_crc32 = 0;
        size_t received_bytes = 0;
        std::vector<uint8_t> buffer;
    };

    bool ValidateDesktopPlan(size_t slot_1based,
                             const std::string& mode,
                             std::string* out_err_code,
                             std::string* out_err_msg) const;

    cJSON* BuildDeviceInfoJson() const;
    cJSON* BuildDesktopSlotsArrayJson() const;
    cJSON* BuildWifiStatusJson(const Note4Config& cfg,
                               const char* message = nullptr) const;
    cJSON* BuildLocationJson(const Note4Config& cfg) const;

    Note4CliHostCallbacks host_;
    std::function<Note4CliBleStatus()> ble_status_cb_;
    std::function<void(bool enabled, size_t tail)> log_subscribe_cb_;

    mutable std::mutex upload_mutex_;
    uint32_t next_transfer_seq_ = 1;
    UploadStaging upload_;
};

#endif  // NOTE4_CLI_RPC_H_
