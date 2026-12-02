#include "zectrix_board.h"

#include <algorithm>
#include <array>

#include "audio_codec.h"
#include "driver/gpio.h"
#include "es8311_audio_codec.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "rtc_pcf8563.h"
#include "zectrix_board_config.h"

namespace {

constexpr char kTag[] = "zectrix_board";
constexpr TickType_t kButtonPoll = pdMS_TO_TICKS(20);
constexpr TickType_t kButtonDebounce = pdMS_TO_TICKS(40);
constexpr TickType_t kChargeOffDebounce = pdMS_TO_TICKS(60);
constexpr TickType_t kUpLongPress = pdMS_TO_TICKS(1500);
constexpr TickType_t kDownLongPress = pdMS_TO_TICKS(1500);
constexpr TickType_t kOkLongPress = pdMS_TO_TICKS(1500);
constexpr TickType_t kPowerComboLongPress = pdMS_TO_TICKS(3000);
constexpr TickType_t kOkDoubleClickWindow = pdMS_TO_TICKS(350);
constexpr adc_channel_t kBatteryAdcChannel = ADC_CHANNEL_3;

struct ButtonDefinition {
    gpio_num_t gpio;
    ZectrixButton button;
};

constexpr std::array<ButtonDefinition, 3> kButtons = {{
    {ZECTRIX_BUTTON_UP, ZectrixButton::kUp},
    {ZECTRIX_BUTTON_DOWN, ZectrixButton::kDown},
    {ZECTRIX_BUTTON_OK, ZectrixButton::kOk},
}};

TickType_t LongPressTicks(ZectrixButton button) {
    if (button == ZectrixButton::kDown) {
        return kDownLongPress;
    }
    if (button == ZectrixButton::kOk) {
        return kOkLongPress;
    }
    if (button == ZectrixButton::kUp) {
        return kUpLongPress;
    }
    return portMAX_DELAY;
}

bool ClickOnPress(ZectrixButton button) {
    // All buttons fire click on release so long-press UP (back), long-press OK
    // (enter settings), and long-press DOWN (shutdown) never emit a spurious click first.
    (void)button;
    return false;
}

}  // namespace

// Called by I2cDevice before transactions so the shared I2C rail stays active.
extern "C" void BoardI2cForcePowerOn() {
    gpio_hold_dis(ZECTRIX_AUX_I2C_POWER);
    gpio_set_level(ZECTRIX_AUX_I2C_POWER, 1);
    gpio_hold_en(ZECTRIX_AUX_I2C_POWER);
}

ZectrixBoard::ZectrixBoard() = default;

ZectrixBoard::~ZectrixBoard() {
    if (charge_isr_installed_) {
        gpio_intr_disable(CHARGE_DETECT_GPIO);
        gpio_intr_disable(CHARGE_FULL_GPIO);
        gpio_wakeup_disable(CHARGE_DETECT_GPIO);
        gpio_wakeup_disable(CHARGE_FULL_GPIO);
        gpio_isr_handler_remove(CHARGE_DETECT_GPIO);
        gpio_isr_handler_remove(CHARGE_FULL_GPIO);
        charge_isr_installed_ = false;
    }
    if (button_isr_installed_) {
        for (const auto& def : kButtons) {
            gpio_isr_handler_remove(def.gpio);
        }
        button_isr_installed_ = false;
    }
    if (button_task_ != nullptr) {
        vTaskDelete(button_task_);
        button_task_ = nullptr;
    }
    audio_.reset();
    rtc_.reset();
    if (i2c_bus_ != nullptr) {
        i2c_del_master_bus(i2c_bus_);
        i2c_bus_ = nullptr;
    }
    if (adc_cali_ != nullptr) {
        adc_cali_delete_scheme_curve_fitting(adc_cali_);
        adc_cali_ = nullptr;
    }
    if (adc_handle_ != nullptr) {
        adc_oneshot_del_unit(adc_handle_);
        adc_handle_ = nullptr;
    }
    if (button_queue_ != nullptr) {
        vQueueDelete(button_queue_);
        button_queue_ = nullptr;
    }
}

esp_err_t ZectrixBoard::InitPowerAndGpio() {
    // Assert battery power latch immediately on boot.
    gpio_hold_dis(ZECTRIX_VBAT_LATCH);
    gpio_set_level(ZECTRIX_VBAT_LATCH, 1);

    gpio_config_t outputs = {};
    outputs.pin_bit_mask = (1ULL << ZECTRIX_VBAT_LATCH) |
                           (1ULL << ZECTRIX_AUX_I2C_POWER) |
                           (1ULL << ZECTRIX_AUDIO_PA) |
                           (1ULL << ZECTRIX_NFC_POWER) |
                           (1ULL << ZECTRIX_POWER_LED);
    outputs.mode = GPIO_MODE_OUTPUT;
    outputs.pull_up_en = GPIO_PULLUP_DISABLE;
    outputs.pull_down_en = GPIO_PULLDOWN_DISABLE;
    outputs.intr_type = GPIO_INTR_DISABLE;
    esp_err_t err = gpio_config(&outputs);
    if (err != ESP_OK) {
        return err;
    }

    gpio_set_level(ZECTRIX_VBAT_LATCH, 1);
    gpio_hold_en(ZECTRIX_VBAT_LATCH);

    // Keep speaker amplifier and NFC power off for low-power dashboard operation.
    gpio_hold_dis(ZECTRIX_AUDIO_PA);
    gpio_set_level(ZECTRIX_AUDIO_PA, 0);
    gpio_hold_en(ZECTRIX_AUDIO_PA);

    gpio_hold_dis(ZECTRIX_NFC_POWER);
    gpio_set_level(ZECTRIX_NFC_POWER, 0);
    gpio_hold_en(ZECTRIX_NFC_POWER);

    // Keep auxiliary rail enabled while active so PCF8563 I2C transactions succeed.
    SetAuxI2cPower(true);
    SetPowerLed(false);

    gpio_config_t inputs = {};
    inputs.pin_bit_mask = (1ULL << ZECTRIX_BUTTON_UP) |
                          (1ULL << ZECTRIX_BUTTON_DOWN) |
                          (1ULL << ZECTRIX_BUTTON_OK);
    inputs.mode = GPIO_MODE_INPUT;
    inputs.pull_up_en = GPIO_PULLUP_ENABLE;
    inputs.pull_down_en = GPIO_PULLDOWN_DISABLE;
    inputs.intr_type = GPIO_INTR_LOW_LEVEL;
    err = gpio_config(&inputs);
    if (err != ESP_OK) {
        return err;
    }
    for (const auto& def : kButtons) {
        gpio_intr_disable(def.gpio);
    }
    return ESP_OK;
}

esp_err_t ZectrixBoard::InitI2c() {
    i2c_master_bus_config_t config = {};
    config.i2c_port = I2C_NUM_0;
    config.sda_io_num = ZECTRIX_I2C_SDA;
    config.scl_io_num = ZECTRIX_I2C_SCL;
    config.clk_source = I2C_CLK_SRC_DEFAULT;
    config.glitch_ignore_cnt = 7;
    config.intr_priority = 0;
    config.trans_queue_depth = 0;
    config.flags.enable_internal_pullup = 1;
    return i2c_new_master_bus(&config, &i2c_bus_);
}

void ZectrixBoard::InitBatteryAdc() {
    adc_oneshot_unit_init_cfg_t unit_config = {};
    unit_config.unit_id = ADC_UNIT_1;
    if (adc_oneshot_new_unit(&unit_config, &adc_handle_) != ESP_OK) {
        adc_handle_ = nullptr;
        ESP_LOGW(kTag, "battery ADC unit initialization failed");
        return;
    }

    adc_oneshot_chan_cfg_t channel_config = {};
    channel_config.atten = ADC_ATTEN_DB_12;
    channel_config.bitwidth = ADC_BITWIDTH_12;
    if (adc_oneshot_config_channel(adc_handle_, kBatteryAdcChannel,
                                   &channel_config) != ESP_OK) {
        adc_oneshot_del_unit(adc_handle_);
        adc_handle_ = nullptr;
        ESP_LOGW(kTag, "battery ADC channel configuration failed");
        return;
    }

    adc_cali_curve_fitting_config_t calibration_config = {};
    calibration_config.unit_id = ADC_UNIT_1;
    calibration_config.chan = kBatteryAdcChannel;
    calibration_config.atten = ADC_ATTEN_DB_12;
    calibration_config.bitwidth = ADC_BITWIDTH_12;
    if (adc_cali_create_scheme_curve_fitting(&calibration_config,
                                             &adc_cali_) != ESP_OK) {
        adc_cali_ = nullptr;
        ESP_LOGW(kTag, "battery ADC calibration is unavailable");
    }
}

esp_err_t ZectrixBoard::Init() {
    esp_err_t err = InitPowerAndGpio();
    if (err != ESP_OK) {
        return err;
    }

    button_queue_ = xQueueCreate(16, sizeof(ZectrixButtonEvent));
    if (button_queue_ == nullptr) {
        return ESP_ERR_NO_MEM;
    }

    InitBatteryAdc();
    const int64_t now_ms = esp_timer_get_time() / 1000;
    charge_status_.Init(CHARGE_DETECT_GPIO, CHARGE_FULL_GPIO, now_ms);
    ReadPowerSnapshot();

    const bool initial_charge_active =
        gpio_get_level(CHARGE_DETECT_GPIO) == CHARGE_DETECT_CHARGING_LEVEL;
    const bool initial_full_active = gpio_get_level(CHARGE_FULL_GPIO) == 1;
    SetChargeLedState(initial_charge_active != initial_full_active);

    // Attach level-triggered GPIO interrupts + light-sleep GPIO wakeup for
    // buttons and charger status pins so ButtonTask sleeps cleanly in light
    // sleep and wakes in <1ms on any press or USB plug/unplug transition.
    const esp_err_t isr_err = gpio_install_isr_service(0);
    if (isr_err == ESP_OK || isr_err == ESP_ERR_INVALID_STATE) {
        bool all_ok = true;
        for (const auto& def : kButtons) {
            if (gpio_isr_handler_add(def.gpio, &ZectrixBoard::ButtonIsrHandler,
                                     this) != ESP_OK) {
                all_ok = false;
            }
            gpio_intr_disable(def.gpio);
            gpio_wakeup_enable(def.gpio, GPIO_INTR_LOW_LEVEL);
        }
        bool charge_ok = true;
        if (gpio_isr_handler_add(CHARGE_DETECT_GPIO,
                                 &ZectrixBoard::ButtonIsrHandler,
                                 this) != ESP_OK) {
            charge_ok = false;
        }
        if (gpio_isr_handler_add(CHARGE_FULL_GPIO,
                                 &ZectrixBoard::ButtonIsrHandler,
                                 this) != ESP_OK) {
            charge_ok = false;
        }
        gpio_intr_disable(CHARGE_DETECT_GPIO);
        gpio_intr_disable(CHARGE_FULL_GPIO);
        esp_sleep_enable_gpio_wakeup();
        button_isr_installed_ = all_ok;
        charge_isr_installed_ = charge_ok;
    }

    if (xTaskCreateWithCaps(ButtonTaskEntry, "zectrix_buttons", 3072, this, 5,
                            &button_task_,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        button_task_ = nullptr;
        return ESP_ERR_NO_MEM;
    }

    err = InitI2c();
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "I2C initialization failed: %s", esp_err_to_name(err));
        return err;
    }

    rtc_ = std::make_unique<RtcPcf8563>(i2c_bus_, ZECTRIX_RTC_ADDR);
    if (!rtc_->Init(ZECTRIX_RTC_INT) ||
        i2c_master_probe(i2c_bus_, ZECTRIX_RTC_ADDR, 200) != ESP_OK) {
        ESP_LOGW(kTag, "RTC PCF8563 is unavailable");
        rtc_.reset();
    }

    ESP_LOGI(kTag, "board initialized (rtc=%d, nfc=off, audio_pa=off)",
             rtc_ != nullptr ? 1 : 0);
    return ESP_OK;
}

void ZectrixBoard::ButtonIsrHandler(void* arg) {
    auto* self = static_cast<ZectrixBoard*>(arg);
    if (self == nullptr || self->button_task_ == nullptr) {
        return;
    }
    // Disable level-triggered interrupts immediately until ButtonTask finishes
    // handling the event and returns to idle sleep (prevents interrupt storms).
    for (const auto& def : kButtons) {
        gpio_intr_disable(def.gpio);
    }
    if (self->charge_isr_installed_) {
        gpio_intr_disable(CHARGE_DETECT_GPIO);
        gpio_intr_disable(CHARGE_FULL_GPIO);
    }
    BaseType_t hp_woken = pdFALSE;
    vTaskNotifyGiveFromISR(self->button_task_, &hp_woken);
    if (hp_woken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

void ZectrixBoard::ButtonTaskEntry(void* arg) {
    static_cast<ZectrixBoard*>(arg)->ButtonTask();
}

void ZectrixBoard::ButtonTask() {
    std::array<ButtonState, kButtons.size()> states = {};
    const TickType_t start = xTaskGetTickCount();
    for (size_t i = 0; i < kButtons.size(); ++i) {
        const int level = gpio_get_level(kButtons[i].gpio);
        states[i].stable_level = level;
        states[i].sampled_level = level;
        states[i].sampled_at = start;
        states[i].armed = level != 0;
    }

    auto read_charge_led_raw = []() -> bool {
        const bool charge_active =
            gpio_get_level(CHARGE_DETECT_GPIO) == CHARGE_DETECT_CHARGING_LEVEL;
        const bool full_active = gpio_get_level(CHARGE_FULL_GPIO) == 1;
        // Steady ON while charging or full; OFF when unplugged or charger fault.
        return charge_active != full_active;
    };

    bool charge_led_on = read_charge_led_raw();
    bool charge_off_pending = false;
    TickType_t charge_off_since = start;
    SetChargeLedState(charge_led_on);

    bool combo_active = false;
    bool combo_long_sent = false;
    TickType_t combo_pressed_at = 0;

    while (true) {
        const TickType_t now = xTaskGetTickCount();
        bool any_active = false;

        const bool raw_charge_led = read_charge_led_raw();
        if (raw_charge_led) {
            charge_off_pending = false;
            if (!charge_led_on) {
                charge_led_on = true;
                SetChargeLedState(true);
            }
        } else if (charge_led_on) {
            if (!charge_off_pending) {
                charge_off_pending = true;
                charge_off_since = now;
            } else if ((now - charge_off_since) >= kChargeOffDebounce) {
                charge_led_on = false;
                charge_off_pending = false;
                SetChargeLedState(false);
            }
        }
        if (charge_off_pending) {
            any_active = true;
        }
        for (size_t i = 0; i < kButtons.size(); ++i) {
            ButtonState& state = states[i];
            const ButtonDefinition& definition = kButtons[i];
            const int sampled = gpio_get_level(definition.gpio);
            if (sampled != state.sampled_level) {
                state.sampled_level = sampled;
                state.sampled_at = now;
            }

            if (sampled != state.stable_level &&
                now - state.sampled_at >= kButtonDebounce) {
                state.stable_level = sampled;
                if (sampled == 0) {
                    if (state.armed) {
                        state.pressed_at = now;
                        state.long_sent = false;
                        state.combo_consumed = false;
                        if (ClickOnPress(definition.button)) {
                            const ZectrixButtonEvent event = {
                                definition.button,
                                ZectrixButtonAction::kClick};
                            xQueueSend(button_queue_, &event, 0);
                        }
                    }
                } else if (!state.armed) {
                    state.armed = true;
                } else {
                    const bool suppress = state.long_sent || state.combo_consumed;
                    state.combo_consumed = false;
                    if (!suppress && !ClickOnPress(definition.button)) {
                        if (definition.button == ZectrixButton::kOk) {
                            if (state.pending_click &&
                                (now - state.pending_click_at) <=
                                    kOkDoubleClickWindow) {
                                state.pending_click = false;
                                const ZectrixButtonEvent event = {
                                    ZectrixButton::kOk,
                                    ZectrixButtonAction::kDoubleClick};
                                xQueueSend(button_queue_, &event, 0);
                            } else {
                                state.pending_click = true;
                                state.pending_click_at = now;
                            }
                        } else {
                            const ZectrixButtonEvent event = {
                                definition.button, ZectrixButtonAction::kClick};
                            xQueueSend(button_queue_, &event, 0);
                        }
                    } else if (definition.button == ZectrixButton::kOk) {
                        state.pending_click = false;
                    }
                }
            }
        }

        // Simultaneous UP (index 0) + DOWN (index 1) 3s long-press combo -> Shutdown.
        // Latching combo_consumed prevents spurious single UP/DOWN clicks or long-presses.
        const bool both_up_down = states[0].armed && states[1].armed &&
                                  states[0].stable_level == 0 &&
                                  states[1].stable_level == 0;
        if (both_up_down) {
            if (!combo_active) {
                combo_active = true;
                combo_long_sent = false;
                combo_pressed_at = now;
                states[0].combo_consumed = true;
                states[1].combo_consumed = true;
                states[0].long_sent = true;
                states[1].long_sent = true;
            } else if (!combo_long_sent &&
                       now - combo_pressed_at >= kPowerComboLongPress) {
                combo_long_sent = true;
                const ZectrixButtonEvent event = {
                    ZectrixButton::kUpDown, ZectrixButtonAction::kLongPress};
                xQueueSend(button_queue_, &event, 0);
            }
        } else {
            combo_active = false;
            combo_long_sent = false;
        }

        for (size_t i = 0; i < kButtons.size(); ++i) {
            ButtonState& state = states[i];
            const ButtonDefinition& definition = kButtons[i];

            // Avoid firing single UP or DOWN long-press while the paired button
            // is already sampled low (e.g. during slight finger stagger into UP+DOWN combo).
            const bool paired_low =
                (i == 0 && states[1].sampled_level == 0) ||
                (i == 1 && states[0].sampled_level == 0);
            if (state.armed && state.stable_level == 0 && !state.long_sent &&
                !state.combo_consumed && !paired_low) {
                const TickType_t threshold = LongPressTicks(definition.button);
                if (threshold != portMAX_DELAY &&
                    now - state.pressed_at >= threshold) {
                    state.long_sent = true;
                    state.pending_click = false;
                    const ZectrixButtonEvent event = {
                        definition.button, ZectrixButtonAction::kLongPress};
                    xQueueSend(button_queue_, &event, 0);
                }
            }

            // Flush deferred single OK click once the double-click window expires.
            if (state.pending_click && state.stable_level == 1 &&
                (now - state.pending_click_at) > kOkDoubleClickWindow) {
                state.pending_click = false;
                const ZectrixButtonEvent event = {
                    definition.button, ZectrixButtonAction::kClick};
                xQueueSend(button_queue_, &event, 0);
            }

            if (!state.armed || state.stable_level == 0 ||
                state.sampled_level == 0 || state.pending_click) {
                any_active = true;
            }
        }
        if (any_active || !button_isr_installed_) {
            vTaskDelay(kButtonPoll);
        } else {
            bool pressed_now = false;
            for (const auto& def : kButtons) {
                if (gpio_get_level(def.gpio) == 0) {
                    pressed_now = true;
                    break;
                }
            }
            if (pressed_now) {
                vTaskDelay(kButtonPoll);
                continue;
            }
            const int detect_lvl = gpio_get_level(CHARGE_DETECT_GPIO);
            const int full_lvl = gpio_get_level(CHARGE_FULL_GPIO);
            const bool charge_now =
                ((detect_lvl == CHARGE_DETECT_CHARGING_LEVEL) !=
                 (full_lvl == 1));
            if (charge_now != charge_led_on) {
                vTaskDelay(kButtonPoll);
                continue;
            }
            if (charge_isr_installed_) {
                const gpio_int_type_t detect_intr =
                    (detect_lvl == 0) ? GPIO_INTR_HIGH_LEVEL
                                      : GPIO_INTR_LOW_LEVEL;
                const gpio_int_type_t full_intr =
                    (full_lvl == 0) ? GPIO_INTR_HIGH_LEVEL
                                    : GPIO_INTR_LOW_LEVEL;
                gpio_set_intr_type(CHARGE_DETECT_GPIO, detect_intr);
                gpio_wakeup_enable(CHARGE_DETECT_GPIO, detect_intr);
                gpio_set_intr_type(CHARGE_FULL_GPIO, full_intr);
                gpio_wakeup_enable(CHARGE_FULL_GPIO, full_intr);
                if (gpio_get_level(CHARGE_DETECT_GPIO) != detect_lvl ||
                    gpio_get_level(CHARGE_FULL_GPIO) != full_lvl) {
                    vTaskDelay(kButtonPoll);
                    continue;
                }
            }
            for (const auto& def : kButtons) {
                gpio_intr_enable(def.gpio);
            }
            if (charge_isr_installed_) {
                gpio_intr_enable(CHARGE_DETECT_GPIO);
                gpio_intr_enable(CHARGE_FULL_GPIO);
            }
            // Sleep until any button press or USB charge pin change wakes us (<1ms).
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(10000));
            if (charge_isr_installed_) {
                gpio_intr_disable(CHARGE_DETECT_GPIO);
                gpio_intr_disable(CHARGE_FULL_GPIO);
                gpio_wakeup_disable(CHARGE_DETECT_GPIO);
                gpio_wakeup_disable(CHARGE_FULL_GPIO);
            }
            for (const auto& def : kButtons) {
                gpio_intr_disable(def.gpio);
            }
        }
    }
}

bool ZectrixBoard::WaitButton(ZectrixButtonEvent* event, TickType_t timeout) {
    if (event == nullptr || button_queue_ == nullptr) {
        return false;
    }
    if (xQueueReceive(button_queue_, event, timeout) != pdTRUE) {
        return false;
    }
    if (event->button == ZectrixButton::kWakeup) {
        return false;
    }
    return true;
}

void ZectrixBoard::WakeWait() {
    if (button_queue_ == nullptr) {
        return;
    }
    const ZectrixButtonEvent wake = {ZectrixButton::kWakeup,
                                     ZectrixButtonAction::kClick};
    xQueueSend(button_queue_, &wake, 0);
}

bool ZectrixBoard::IsUsbPowerPresent() const {
    return (gpio_get_level(CHARGE_DETECT_GPIO) == CHARGE_DETECT_CHARGING_LEVEL) ||
           (gpio_get_level(CHARGE_FULL_GPIO) == 1);
}

AudioCodec* ZectrixBoard::PrepareAudio() {
    std::lock_guard<std::mutex> lock(audio_mutex_);
    if (audio_ == nullptr) {
        audio_ = std::make_unique<Es8311AudioCodec>(
            i2c_bus_, I2C_NUM_0, ZECTRIX_AUDIO_SAMPLE_RATE,
            ZECTRIX_AUDIO_SAMPLE_RATE, ZECTRIX_AUDIO_MCLK,
            ZECTRIX_AUDIO_BCLK, ZECTRIX_AUDIO_WS, ZECTRIX_AUDIO_DOUT,
            ZECTRIX_AUDIO_DIN, ZECTRIX_AUDIO_PA, ES8311_CODEC_DEFAULT_ADDR);
    }
    if (!audio_->valid()) {
        return audio_.get();
    }
    audio_started_ = true;
    return audio_.get();
}

void ZectrixBoard::ShutdownAudio() {
    std::lock_guard<std::mutex> lock(audio_mutex_);
    if (audio_ != nullptr) {
        audio_->EnableInput(false);
        audio_->EnableOutput(false);
        audio_.reset();
    }
    audio_started_ = false;
    gpio_hold_dis(ZECTRIX_AUDIO_PA);
    gpio_set_level(ZECTRIX_AUDIO_PA, 0);
    gpio_hold_en(ZECTRIX_AUDIO_PA);
}

bool ZectrixBoard::ReadBatteryVoltageMv(uint16_t* voltage_mv) {
    if (voltage_mv == nullptr || adc_handle_ == nullptr ||
        adc_cali_ == nullptr) {
        return false;
    }

    // Take 16 ADC samples and compute a trimmed mean (discard 4 lowest and 4
    // highest) to reject ESP32-S3 SAR ADC impulse spikes from Wi-Fi / EPD switching.
    constexpr size_t kSampleCount = 16;
    constexpr size_t kTrimCount = 4;
    std::array<int, kSampleCount> samples = {};
    for (size_t i = 0; i < kSampleCount; ++i) {
        int raw = 0;
        int pin_mv = 0;
        if (adc_oneshot_read(adc_handle_, kBatteryAdcChannel, &raw) != ESP_OK ||
            adc_cali_raw_to_voltage(adc_cali_, raw, &pin_mv) != ESP_OK) {
            return false;
        }
        samples[i] = std::max(0, pin_mv * 2);
    }

    std::sort(samples.begin(), samples.end());
    int trimmed_sum = 0;
    constexpr size_t kKeptCount = kSampleCount - 2 * kTrimCount;
    for (size_t i = kTrimCount; i < kSampleCount - kTrimCount; ++i) {
        trimmed_sum += samples[i];
    }
    const int average_mv =
        (trimmed_sum + static_cast<int>(kKeptCount / 2)) /
        static_cast<int>(kKeptCount);
    *voltage_mv = static_cast<uint16_t>(std::clamp(average_mv, 0, 65535));
    return average_mv > 0;
}

ZectrixPowerSnapshot ZectrixBoard::ReadPowerSnapshot() {
    std::lock_guard<std::mutex> lock(power_mutex_);
    const int64_t now_ms = esp_timer_get_time() / 1000;
    ZectrixPowerSnapshot result;
    result.battery_valid = ReadBatteryVoltageMv(&result.battery_mv);
    charge_status_.Tick(now_ms, result.battery_mv, result.battery_valid);
    result.charge = charge_status_.Get();

    BatteryEstimator::Mode mode = BatteryEstimator::Mode::kDischarging;
    if (result.charge.no_battery || result.charge.fault) {
        mode = BatteryEstimator::Mode::kInvalid;
    } else if (result.charge.full) {
        mode = BatteryEstimator::Mode::kFull;
    } else if (result.charge.constant_voltage) {
        mode = BatteryEstimator::Mode::kChargingCv;
    } else if (result.charge.charging) {
        mode = BatteryEstimator::Mode::kChargingCc;
    }

    result.battery_percent = battery_estimator_.Update(
        now_ms, result.battery_mv, result.battery_valid, mode);
    return result;
}

void ZectrixBoard::SetLedEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(led_mutex_);
    led_master_enabled_ = enabled;
    ApplyPowerLedLocked();
}

bool ZectrixBoard::IsLedEnabled() const {
    std::lock_guard<std::mutex> lock(led_mutex_);
    return led_master_enabled_;
}

void ZectrixBoard::SetPowerLed(bool on) {
    std::lock_guard<std::mutex> lock(led_mutex_);
    led_user_on_ = on;
    ApplyPowerLedLocked();
}

void ZectrixBoard::SetChargeLedState(bool on) {
    std::lock_guard<std::mutex> lock(led_mutex_);
    led_charge_on_ = on;
    ApplyPowerLedLocked();
}

void ZectrixBoard::ApplyPowerLedLocked() {
    const bool physical_on =
        led_master_enabled_ && (led_charge_on_ || led_user_on_);
    if (led_initialized_ && physical_on == led_physical_on_) {
        return;
    }
    gpio_hold_dis(ZECTRIX_POWER_LED);
    gpio_set_level(ZECTRIX_POWER_LED, physical_on ? 0 : 1);
    gpio_hold_en(ZECTRIX_POWER_LED);
    led_physical_on_ = physical_on;
    led_initialized_ = true;
}

void ZectrixBoard::SetAuxI2cPower(bool on) {
    gpio_hold_dis(ZECTRIX_AUX_I2C_POWER);
    gpio_set_level(ZECTRIX_AUX_I2C_POWER, on ? 1 : 0);
    gpio_hold_en(ZECTRIX_AUX_I2C_POWER);
}

void ZectrixBoard::CutBatteryPower() {
    gpio_hold_dis(ZECTRIX_VBAT_LATCH);
    gpio_set_level(ZECTRIX_VBAT_LATCH, 0);
    gpio_hold_en(ZECTRIX_VBAT_LATCH);
}
