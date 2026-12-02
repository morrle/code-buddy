#include "note4_cli_usb.h"

#include <cstring>
#include <string>

#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/idf_additions.h"
#include "note4_cli_log_hub.h"
#include "note4_cli_rpc.h"
#include "zectrix_board_config.h"

namespace {

constexpr char kTag[] = "note4_cli_usb";
constexpr char kRpcPrefix[] = "@CB1:";
constexpr size_t kRpcPrefixLen = 5;
constexpr size_t kMaxLineBytes = 16384;

}  // namespace

Note4CliUsb::Note4CliUsb(Note4CliRpc* rpc, Note4CliLogHub* log_hub)
    : rpc_(rpc), log_hub_(log_hub) {}

Note4CliUsb::~Note4CliUsb() { Stop(); }

esp_err_t Note4CliUsb::Start() {
    if (running_.load(std::memory_order_acquire)) {
        return ESP_OK;
    }

    if (!usb_serial_jtag_is_driver_installed()) {
        usb_serial_jtag_driver_config_t cfg = {
            .tx_buffer_size = 512,
            .rx_buffer_size = 1024,
        };
        const esp_err_t err = usb_serial_jtag_driver_install(&cfg);
        if (err != ESP_OK) {
            ESP_LOGE(kTag, "usb_serial_jtag_driver_install failed: %s",
                     esp_err_to_name(err));
            return err;
        }
        usb_serial_jtag_vfs_use_driver();
    }

    running_.store(true, std::memory_order_release);
    task_running_.store(true, std::memory_order_release);
#if CONFIG_PM_ENABLE
    if (pm_no_ls_lock_ == nullptr) {
        esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "note4_usb",
                           &pm_no_ls_lock_);
    }
#endif
    if (xTaskCreateWithCaps(RxTaskEntry, "note4_cli_usb", 8192, this, 4,
                            &task_,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        running_.store(false, std::memory_order_release);
        task_running_.store(false, std::memory_order_release);
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(kTag, "USB @CB1: RPC server started");
    return ESP_OK;
}

void Note4CliUsb::UpdateLightSleepLock(bool keep_awake) {
#if CONFIG_PM_ENABLE
    if (pm_no_ls_lock_ == nullptr) {
        return;
    }
    if (keep_awake && !pm_lock_held_) {
        if (esp_pm_lock_acquire(pm_no_ls_lock_) == ESP_OK) {
            pm_lock_held_ = true;
        }
    } else if (!keep_awake && pm_lock_held_) {
        if (esp_pm_lock_release(pm_no_ls_lock_) == ESP_OK) {
            pm_lock_held_ = false;
        }
    }
#else
    (void)keep_awake;
#endif
}

void Note4CliUsb::Stop() {
    if (!running_.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    for (int i = 0; i < 60 && task_running_.load(std::memory_order_acquire);
         ++i) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (!task_running_.load(std::memory_order_acquire) && task_ != nullptr) {
        vTaskDeleteWithCaps(task_);
        task_ = nullptr;
    }
    UpdateLightSleepLock(false);
#if CONFIG_PM_ENABLE
    if (pm_no_ls_lock_ != nullptr) {
        esp_pm_lock_delete(pm_no_ls_lock_);
        pm_no_ls_lock_ = nullptr;
    }
#endif
}

void Note4CliUsb::RxTaskEntry(void* arg) {
    auto* self = static_cast<Note4CliUsb*>(arg);
    self->RxLoop();
    self->UpdateLightSleepLock(false);
    self->task_running_.store(false, std::memory_order_release);
    vTaskSuspend(nullptr);
}

void Note4CliUsb::RxLoop() {
    uint8_t chunk[256];
    std::string line_buf;
    line_buf.reserve(512);
    bool dropping_oversize = false;
    int unplugged_streak = 0;

    while (running_.load(std::memory_order_acquire)) {
        const bool usb_connected = usb_serial_jtag_is_connected();
        const bool usb_power =
            (gpio_get_level(CHARGE_DETECT_GPIO) == CHARGE_DETECT_CHARGING_LEVEL) ||
            (gpio_get_level(CHARGE_FULL_GPIO) == 1);
        if (usb_connected || usb_power) {
            unplugged_streak = 0;
            UpdateLightSleepLock(true);
        } else if (++unplugged_streak >= 3) {
            // Release light-sleep veto once cleanly on battery so ESP32-S3
            // can enter tickless light sleep for multi-day standby.
            UpdateLightSleepLock(false);
        }

        if (!usb_connected) {
            if (!line_buf.empty() || dropping_oversize) {
                line_buf.clear();
                dropping_oversize = false;
            }
            vTaskDelay(pdMS_TO_TICKS(usb_power ? 300 : 1000));
            continue;
        }
        const int n =
            usb_serial_jtag_read_bytes(chunk, sizeof(chunk), pdMS_TO_TICKS(200));
        if (n <= 0) {
            continue;
        }

        for (int i = 0; i < n; ++i) {
            const char c = static_cast<char>(chunk[i]);
            if (c == '\r') {
                continue;
            }
            if (c == '\n') {
                if (!dropping_oversize && line_buf.size() > kRpcPrefixLen &&
                    std::memcmp(line_buf.data(), kRpcPrefix, kRpcPrefixLen) ==
                        0) {
                    const std::string payload = line_buf.substr(kRpcPrefixLen);
                    const std::string resp_json = rpc_->HandleRpcEnvelope(
                        payload, Note4CliTransportKind::kUsb);
                    std::string out_frame;
                    out_frame.reserve(kRpcPrefixLen + resp_json.size() + 2);
                    out_frame.append(kRpcPrefix, kRpcPrefixLen);
                    out_frame.append(resp_json);
                    out_frame.push_back('\n');
                    if (log_hub_ != nullptr) {
                        log_hub_->WriteConsoleAtomic(out_frame.data(),
                                                     out_frame.size());
                    } else {
                        usb_serial_jtag_write_bytes(out_frame.data(),
                                                    out_frame.size(),
                                                    pdMS_TO_TICKS(500));
                    }
                }
                line_buf.clear();
                dropping_oversize = false;
                continue;
            }

            if (dropping_oversize) {
                continue;
            }
            if (line_buf.size() < kMaxLineBytes) {
                line_buf.push_back(c);
            } else {
                dropping_oversize = true;
                line_buf.clear();
            }
        }
    }
}
