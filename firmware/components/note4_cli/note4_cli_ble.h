#ifndef NOTE4_CLI_BLE_H_
#define NOTE4_CLI_BLE_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "note4_status_bar.h"

class Note4CliLogHub;
class Note4CliRpc;

// 5-byte frame header reassembler matching cli/src/protocol.rs:
// [flags: u8][seq: u16 LE][len: u16 LE][payload bytes...]
class Note4BleFrameReassembler {
public:
    static constexpr uint8_t kFlagStart = 0x01;
    static constexpr uint8_t kFlagEnd = 0x02;
    static constexpr size_t kMaxMessageBytes = 32768;

    void Reset();
    // Returns true and writes full payload to *out_msg when a complete message finishes.
    bool Push(const uint8_t* data, size_t len, std::string* out_msg);

private:
    std::string buffer_;
    uint16_t expected_seq_ = 0;
    bool in_progress_ = false;
};

class Note4CliBle {
public:
    Note4CliBle(Note4CliRpc* rpc, Note4CliLogHub* log_hub);
    ~Note4CliBle();

    void SetStateCallback(std::function<void(BleIconState)> cb) {
        on_state_changed_ = std::move(cb);
    }

    esp_err_t Start(const std::string& device_name);
    void Stop();

    // Called from RPC `logs.subscribe`.
    void SetLogSubscription(bool enabled, size_t tail_lines);

    bool IsEnabled() const { return enabled_.load(std::memory_order_acquire); }
    bool IsConnected() const { return connected_.load(std::memory_order_acquire); }
    std::string DeviceName() const { return device_name_; }

private:
    static void NimbleHostTask(void* param);
    static void WorkerTaskEntry(void* arg);
    static void OnSync();
    static void OnReset(int reason);
    static int GapEventCb(struct ble_gap_event* event, void* arg);
    static int GattAccessCb(uint16_t conn_handle,
                            uint16_t attr_handle,
                            struct ble_gatt_access_ctxt* ctxt,
                            void* arg);

    void StartAdvertising();
    void WorkerLoop();
    void SendRpcResponseFrames(uint16_t conn_handle, const std::string& payload);
    void SendLogRawText(const std::string& text);
    void NotifyState(BleIconState state);
    void SyncLogHubSubscription();

    Note4CliRpc* rpc_ = nullptr;
    Note4CliLogHub* log_hub_ = nullptr;
    std::function<void(BleIconState)> on_state_changed_;

    std::string device_name_;
    uint8_t own_addr_type_ = 0;
    std::atomic<bool> enabled_{false};
    std::atomic<bool> connected_{false};
    std::atomic<bool> running_{false};
    std::atomic<bool> worker_running_{false};
    std::atomic<bool> host_running_{false};
    std::atomic<uint16_t> conn_handle_{0xFFFF};
    std::atomic<uint16_t> mtu_{23};
    std::atomic<bool> rpc_tx_subscribed_{false};
    std::atomic<bool> log_tx_subscribed_{false};
    std::atomic<bool> log_stream_enabled_{false};
    std::atomic<bool> log_hub_counted_{false};

    uint16_t rpc_rx_val_handle_ = 0;
    uint16_t rpc_tx_val_handle_ = 0;
    uint16_t log_tx_val_handle_ = 0;
    uint16_t stream_rx_val_handle_ = 0;
    uint32_t log_sink_id_ = 0;

    std::mutex rx_mutex_;
    Note4BleFrameReassembler rpc_reassembler_;
    Note4BleFrameReassembler stream_reassembler_;

    struct PendingRpc {
        uint16_t conn_handle = 0xFFFF;
        std::string payload;
        bool is_stream_push = false;
    };
    std::mutex queue_mutex_;
    std::deque<PendingRpc> rpc_queue_;
    SemaphoreHandle_t worker_sem_ = nullptr;
    TaskHandle_t worker_task_ = nullptr;
    TaskHandle_t host_task_ = nullptr;
};

#endif  // NOTE4_CLI_BLE_H_
