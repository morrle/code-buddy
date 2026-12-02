#ifndef NOTE4_CLI_LOG_HUB_H_
#define NOTE4_CLI_LOG_HUB_H_

#include <atomic>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

class Note4CliLogHub {
public:
    static constexpr size_t kMaxRingLines = 128;
    static constexpr size_t kMaxPendingQueue = 64;
    static constexpr size_t kMaxLineBytes = 256;

    using LogSinkFn = std::function<void(const std::string& line)>;

    Note4CliLogHub() = default;
    ~Note4CliLogHub();

    // Install esp_log_set_vprintf hook and start async log fan-out task.
    esp_err_t Start();
    void Stop();

    // Atomically write a complete framed line (e.g. "@CB1:{...}\n") to USB
    // serial without interleaving with concurrent ESP_LOG* output.
    void WriteConsoleAtomic(const char* data, size_t len);

    // Retrieve up to `tail` most recent log lines from the ring buffer.
    std::vector<std::string> GetTailLines(size_t tail) const;

    // Register/unregister a live log sink (e.g. WS broadcaster, BLE LOG_TX).
    // Returns a non-zero sink ID.
    uint32_t AddSink(LogSinkFn sink);
    void RemoveSink(uint32_t sink_id);

    // Track whether any client is actively subscribed to live log streaming.
    // Avoids waking the fan-out task and copying sinks when no listener exists.
    void SetLiveSubscriberDelta(int delta);

private:
    static int VprintfHook(const char* fmt, va_list args);
    static void DispatchTaskEntry(void* arg);
    int HandleVprintf(const char* fmt, va_list args);
    void DispatchLoop();
    void PushLine(const char* data, size_t len);

    vprintf_like_t orig_vprintf_ = nullptr;
    std::atomic<bool> running_{false};
    std::atomic<bool> task_running_{false};
    TaskHandle_t task_ = nullptr;
    SemaphoreHandle_t notify_sem_ = nullptr;

    mutable std::mutex console_mutex_;
    mutable std::mutex ring_mutex_;

    // Flat PSRAM-backed fixed-slot ring buffers (zero internal SRAM overhead).
    char* ring_buf_ = nullptr;
    size_t ring_head_ = 0;
    size_t ring_count_ = 0;

    char* pending_buf_ = nullptr;
    size_t pending_head_ = 0;
    size_t pending_count_ = 0;

    struct SinkEntry {
        uint32_t id = 0;
        LogSinkFn fn;
    };
    mutable std::mutex sinks_mutex_;
    uint32_t next_sink_id_ = 1;
    std::vector<SinkEntry> sinks_;
    std::atomic<int> live_subscribers_{0};
};

#endif  // NOTE4_CLI_LOG_HUB_H_
