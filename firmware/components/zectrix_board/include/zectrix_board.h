#ifndef ZECTRIX_BOARD_H_
#define ZECTRIX_BOARD_H_

#include <cstdint>
#include <memory>
#include <mutex>

#include "battery_estimator.h"
#include "charge_status.h"
#include "driver/i2c_master.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

class AudioCodec;
class RtcPcf8563;

enum class ZectrixButton : uint8_t {
    kUp = 0,
    kDown,
    kOk,
    kUpDown,  // Simultaneous UP + DOWN combo (3s long-press shutdown)
    kWakeup,  // Internal sentinel to wake WaitButton() immediately on async events
};

enum class ZectrixButtonAction : uint8_t {
    kClick = 0,
    kLongPress,
    kDoubleClick,
};

struct ZectrixButtonEvent {
    ZectrixButton button = ZectrixButton::kOk;
    ZectrixButtonAction action = ZectrixButtonAction::kClick;
};

struct ZectrixPowerSnapshot {
    bool battery_valid = false;
    uint16_t battery_mv = 0;
    uint8_t battery_percent = 0;
    ChargeStatus::Snapshot charge = {};
};

class ZectrixBoard {
public:
    ZectrixBoard();
    ~ZectrixBoard();

    esp_err_t Init();
    bool WaitButton(ZectrixButtonEvent* event, TickType_t timeout);
    void WakeWait();
    bool IsUsbPowerPresent() const;

    RtcPcf8563* rtc() const { return rtc_.get(); }
    AudioCodec* PrepareAudio();
    void ShutdownAudio();
    i2c_master_bus_handle_t i2c_bus() const { return i2c_bus_; }

    ZectrixPowerSnapshot ReadPowerSnapshot();
    // Master enable switch from Settings ("LED 指示灯"). When disabled, the
    // physical LED is forced off and cannot be turned on by charging or callers.
    void SetLedEnabled(bool enabled);
    bool IsLedEnabled() const;
    // Request power LED on/off from application modules (gated by SetLedEnabled).
    void SetPowerLed(bool on);
    void SetAuxI2cPower(bool on);
    void CutBatteryPower();

private:
    struct ButtonState {
        int stable_level = 1;
        int sampled_level = 1;
        TickType_t sampled_at = 0;
        TickType_t pressed_at = 0;
        TickType_t pending_click_at = 0;
        bool armed = false;
        bool long_sent = false;
        bool combo_consumed = false;
        bool pending_click = false;
    };

    static void ButtonIsrHandler(void* arg);
    static void ButtonTaskEntry(void* arg);
    void ButtonTask();
    esp_err_t InitPowerAndGpio();
    esp_err_t InitI2c();
    void InitBatteryAdc();
    bool ReadBatteryVoltageMv(uint16_t* voltage_mv);
    void SetChargeLedState(bool on);
    void ApplyPowerLedLocked();

    mutable std::mutex power_mutex_;
    mutable std::mutex audio_mutex_;
    mutable std::mutex led_mutex_;
    i2c_master_bus_handle_t i2c_bus_ = nullptr;
    adc_oneshot_unit_handle_t adc_handle_ = nullptr;
    adc_cali_handle_t adc_cali_ = nullptr;
    QueueHandle_t button_queue_ = nullptr;
    TaskHandle_t button_task_ = nullptr;
    bool button_isr_installed_ = false;
    bool charge_isr_installed_ = false;
    bool led_master_enabled_ = false;
    bool led_charge_on_ = false;
    bool led_user_on_ = false;
    bool led_physical_on_ = false;
    bool led_initialized_ = false;
    std::unique_ptr<RtcPcf8563> rtc_;
    std::unique_ptr<AudioCodec> audio_;
    ChargeStatus charge_status_;
    BatteryEstimator battery_estimator_;
    bool audio_started_ = false;
};

#endif  // ZECTRIX_BOARD_H_
