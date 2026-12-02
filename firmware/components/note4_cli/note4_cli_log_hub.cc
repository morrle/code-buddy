#include "note4_cli_log_hub.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>

#include "driver/usb_serial_jtag.h"
#include "esp_heap_caps.h"
#include "freertos/idf_additions.h"

namespace {

std::atomic<Note4CliLogHub*> g_active_log_hub{nullptr};
// Simple per-task re-entrancy guard (avoids deadlock/log storm if logging
// happens while inside HandleVprintf or a log sink).
std::atomic<TaskHandle_t> g_in_vprintf_task{nullptr};

void CopySlotLine(char* dst, const char* data, size_t len) {
    const size_t max_copy = Note4CliLogHub::kMaxLineBytes - 2;
    size_t copy_len = std::min(len, max_copy);
    if (copy_len > 0) {
        std::memcpy(dst, data, copy_len);
    }
    if (copy_len == 0 || dst[copy_len - 1] != '\n') {
        dst[copy_len++] = '\n';
    }
    dst[copy_len] = '\0';
}

}  // namespace

Note4CliLogHub::~Note4CliLogHub() { Stop(); }

esp_err_t Note4CliLogHub::Start() {
    if (running_.load(std::memory_order_acquire)) {
        return ESP_OK;
    }

    if (ring_buf_ == nullptr) {
        ring_buf_ = static_cast<char*>(heap_caps_calloc_prefer(
            kMaxRingLines * kMaxLineBytes, 1, 2,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_8BIT));
    }
    if (pending_buf_ == nullptr) {
        pending_buf_ = static_cast<char*>(heap_caps_calloc_prefer(
            kMaxPendingQueue * kMaxLineBytes, 1, 2,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_8BIT));
    }
    if (ring_buf_ == nullptr || pending_buf_ == nullptr) {
        if (ring_buf_ != nullptr) {
            heap_caps_free(ring_buf_);
            ring_buf_ = nullptr;
        }
        if (pending_buf_ != nullptr) {
            heap_caps_free(pending_buf_);
            pending_buf_ = nullptr;
        }
        return ESP_ERR_NO_MEM;
    }

    notify_sem_ = xSemaphoreCreateBinary();
    if (notify_sem_ == nullptr) {
        return ESP_ERR_NO_MEM;
    }

    running_.store(true, std::memory_order_release);
    task_running_.store(true, std::memory_order_release);
    if (xTaskCreateWithCaps(DispatchTaskEntry, "note4_loghub", 4096, this, 3,
                            &task_,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        running_.store(false, std::memory_order_release);
        task_running_.store(false, std::memory_order_release);
        vSemaphoreDelete(notify_sem_);
        notify_sem_ = nullptr;
        return ESP_ERR_NO_MEM;
    }

    g_active_log_hub.store(this, std::memory_order_release);
    orig_vprintf_ = esp_log_set_vprintf(&Note4CliLogHub::VprintfHook);
    return ESP_OK;
}

void Note4CliLogHub::Stop() {
    if (!running_.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    if (orig_vprintf_ != nullptr) {
        esp_log_set_vprintf(orig_vprintf_);
        orig_vprintf_ = nullptr;
    }
    Note4CliLogHub* expected = this;
    g_active_log_hub.compare_exchange_strong(expected, nullptr,
                                             std::memory_order_acq_rel);
    if (notify_sem_ != nullptr) {
        xSemaphoreGive(notify_sem_);
    }
    for (int i = 0; i < 100 && task_running_.load(std::memory_order_acquire);
         ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (!task_running_.load(std::memory_order_acquire)) {
        if (task_ != nullptr) {
            vTaskDeleteWithCaps(task_);
            task_ = nullptr;
        }
        if (notify_sem_ != nullptr) {
            vSemaphoreDelete(notify_sem_);
            notify_sem_ = nullptr;
        }
        if (ring_buf_ != nullptr) {
            heap_caps_free(ring_buf_);
            ring_buf_ = nullptr;
        }
        if (pending_buf_ != nullptr) {
            heap_caps_free(pending_buf_);
            pending_buf_ = nullptr;
        }
        ring_head_ = 0;
        ring_count_ = 0;
        pending_head_ = 0;
        pending_count_ = 0;
    }
}

void Note4CliLogHub::WriteConsoleAtomic(const char* data, size_t len) {
    if (data == nullptr || len == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(console_mutex_);
    if (usb_serial_jtag_is_driver_installed()) {
        if (!usb_serial_jtag_is_connected()) {
            return;
        }
        size_t sent = 0;
        while (sent < len) {
            if (!usb_serial_jtag_is_connected()) {
                break;
            }
            const size_t chunk = std::min<size_t>(len - sent, 256);
            const int n = usb_serial_jtag_write_bytes(
                data + sent, chunk, pdMS_TO_TICKS(200));
            if (n <= 0) {
                break;
            }
            sent += static_cast<size_t>(n);
        }
        if (sent > 0 && usb_serial_jtag_is_connected()) {
            usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(100));
        }
    } else {
        std::fwrite(data, 1, len, stdout);
        std::fflush(stdout);
    }
}

std::vector<std::string> Note4CliLogHub::GetTailLines(size_t tail) const {
    std::lock_guard<std::mutex> lock(ring_mutex_);
    std::vector<std::string> out;
    if (tail == 0 || ring_count_ == 0 || ring_buf_ == nullptr) {
        return out;
    }
    const size_t take = std::min(tail, ring_count_);
    const size_t skip = ring_count_ - take;
    out.reserve(take);
    for (size_t i = 0; i < take; ++i) {
        const size_t slot = (ring_head_ + skip + i) % kMaxRingLines;
        out.emplace_back(ring_buf_ + slot * kMaxLineBytes);
    }
    return out;
}

uint32_t Note4CliLogHub::AddSink(LogSinkFn sink) {
    if (!sink) {
        return 0;
    }
    std::lock_guard<std::mutex> lock(sinks_mutex_);
    const uint32_t id = next_sink_id_++;
    sinks_.push_back({id, std::move(sink)});
    return id;
}

void Note4CliLogHub::RemoveSink(uint32_t sink_id) {
    if (sink_id == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(sinks_mutex_);
    sinks_.erase(std::remove_if(sinks_.begin(), sinks_.end(),
                                [sink_id](const SinkEntry& e) {
                                    return e.id == sink_id;
                                }),
                 sinks_.end());
}

void Note4CliLogHub::SetLiveSubscriberDelta(int delta) {
    int cur = live_subscribers_.load(std::memory_order_acquire);
    while (true) {
        const int next = std::max(0, cur + delta);
        if (live_subscribers_.compare_exchange_weak(
                cur, next, std::memory_order_acq_rel)) {
            break;
        }
    }
}

int Note4CliLogHub::VprintfHook(const char* fmt, va_list args) {
    Note4CliLogHub* hub = g_active_log_hub.load(std::memory_order_acquire);
    if (hub == nullptr) {
        return std::vprintf(fmt, args);
    }
    return hub->HandleVprintf(fmt, args);
}

int Note4CliLogHub::HandleVprintf(const char* fmt, va_list args) {
    if (xPortInIsrContext()) {
        return 0;
    }
    const TaskHandle_t cur_task = xTaskGetCurrentTaskHandle();
    if (g_in_vprintf_task.load(std::memory_order_acquire) == cur_task) {
        // Prevent recursive deadlock if a log fires inside the log hook itself.
        return 0;
    }

    char buf[384];
    va_list copy;
    va_copy(copy, args);
    const int n = std::vsnprintf(buf, sizeof(buf), fmt, copy);
    va_end(copy);

    const size_t actual_len =
        (n > 0) ? std::min<size_t>(static_cast<size_t>(n), sizeof(buf) - 1) : 0;
    if (actual_len == 0) {
        return n;
    }

    // 1. Write to console atomically so USB @CB1: RPC responses never interleave.
    //    Use non-blocking (0 tick) write so logging NEVER stalls Wi-Fi/BLE/HTTP
    //    or triggers a mutex pileup when USB is plugged into a PC for power
    //    without an open serial monitor draining the 4KB USB TX FIFO.
    {
        std::lock_guard<std::mutex> lock(console_mutex_);
        g_in_vprintf_task.store(cur_task, std::memory_order_release);
        if (usb_serial_jtag_is_driver_installed()) {
            if (usb_serial_jtag_is_connected()) {
                usb_serial_jtag_write_bytes(buf, actual_len, 0);
            }
        } else if (orig_vprintf_ != nullptr) {
            orig_vprintf_(fmt, args);
        } else {
            std::fwrite(buf, 1, actual_len, stdout);
        }
        g_in_vprintf_task.store(nullptr, std::memory_order_release);
    }

    // 2. Append to PSRAM ring buffer and signal async fan-out task.
    //    Avoid log amplification storm if DispatchTask itself logs an error.
    if (running_.load(std::memory_order_acquire) && cur_task != task_) {
        PushLine(buf, actual_len);
    }
    return n;
}

void Note4CliLogHub::PushLine(const char* data, size_t len) {
    const bool has_listeners =
        live_subscribers_.load(std::memory_order_acquire) > 0;
    {
        std::lock_guard<std::mutex> lock(ring_mutex_);
        if (ring_buf_ != nullptr) {
            const size_t slot = (ring_head_ + ring_count_) % kMaxRingLines;
            CopySlotLine(ring_buf_ + slot * kMaxLineBytes, data, len);
            if (ring_count_ < kMaxRingLines) {
                ++ring_count_;
            } else {
                ring_head_ = (ring_head_ + 1) % kMaxRingLines;
            }
        }
        if (has_listeners && pending_buf_ != nullptr) {
            const size_t slot =
                (pending_head_ + pending_count_) % kMaxPendingQueue;
            CopySlotLine(pending_buf_ + slot * kMaxLineBytes, data, len);
            if (pending_count_ < kMaxPendingQueue) {
                ++pending_count_;
            } else {
                pending_head_ = (pending_head_ + 1) % kMaxPendingQueue;
            }
        }
    }
    if (has_listeners && notify_sem_ != nullptr) {
        xSemaphoreGive(notify_sem_);
    }
}

void Note4CliLogHub::DispatchTaskEntry(void* arg) {
    auto* self = static_cast<Note4CliLogHub*>(arg);
    self->DispatchLoop();
    self->task_running_.store(false, std::memory_order_release);
    vTaskSuspend(nullptr);
}

void Note4CliLogHub::DispatchLoop() {
    while (running_.load(std::memory_order_acquire)) {
        xSemaphoreTake(notify_sem_, portMAX_DELAY);
        while (running_.load(std::memory_order_acquire)) {
            std::string line;
            {
                std::lock_guard<std::mutex> lock(ring_mutex_);
                if (pending_count_ == 0 || pending_buf_ == nullptr) {
                    break;
                }
                line.assign(pending_buf_ + pending_head_ * kMaxLineBytes);
                pending_head_ = (pending_head_ + 1) % kMaxPendingQueue;
                --pending_count_;
            }

            std::vector<LogSinkFn> sinks_copy;
            {
                std::lock_guard<std::mutex> lock(sinks_mutex_);
                sinks_copy.reserve(sinks_.size());
                for (const auto& s : sinks_) {
                    sinks_copy.push_back(s.fn);
                }
            }
            for (const auto& fn : sinks_copy) {
                if (fn) {
                    fn(line);
                }
            }
        }
    }
}
