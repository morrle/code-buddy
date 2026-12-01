#ifndef NOTE4_CLI_USB_H_
#define NOTE4_CLI_USB_H_

#include <atomic>

#include "esp_err.h"
#include "esp_pm.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

class Note4CliLogHub;
class Note4CliRpc;

// USB-Serial/JTAG @CB1: framed JSON-RPC listener multiplexed with ESP-IDF logs.
class Note4CliUsb {
public:
    Note4CliUsb(Note4CliRpc* rpc, Note4CliLogHub* log_hub);
    ~Note4CliUsb();

    esp_err_t Start();
    void Stop();

private:
    static void RxTaskEntry(void* arg);
    void RxLoop();
    void UpdateLightSleepLock(bool keep_awake);

    Note4CliRpc* rpc_ = nullptr;
    Note4CliLogHub* log_hub_ = nullptr;
    std::atomic<bool> running_{false};
    std::atomic<bool> task_running_{false};
    TaskHandle_t task_ = nullptr;
    esp_pm_lock_handle_t pm_no_ls_lock_ = nullptr;
    bool pm_lock_held_ = false;
};

#endif  // NOTE4_CLI_USB_H_
