#ifndef ZECTRIX_BATTERY_ESTIMATOR_H_
#define ZECTRIX_BATTERY_ESTIMATOR_H_

#include <cstdint>

class BatteryEstimator {
public:
    enum class Mode : uint8_t {
        kDischarging = 0,
        kChargingCc,   // Precharge / constant-current charging (higher IR rise)
        kChargingCv,   // Constant-voltage charging (tapering IR rise)
        kFull,         // Charger confirmed full
        kInvalid,      // Missing battery or charger fault
    };

    BatteryEstimator() = default;

    // Reset all internal filter/monotonic state (e.g., on battery removal/fault).
    void Reset();

    // Update estimator with a new trimmed-mean battery voltage sample (mV),
    // timestamp (ms), and current charge mode. Returns the smoothed, monotonic
    // display percentage in [0, 100].
    uint8_t Update(int64_t now_ms, uint16_t raw_mv, bool valid, Mode mode);

    // Piecewise-linear 1S Li-Po OCV -> SOC (%) lookup in [0.0f, 100.0f].
    static float VoltageToSoc(float mv);

    bool initialized() const { return initialized_; }
    uint8_t percent() const { return displayed_percent_; }
    float filtered_mv() const { return filtered_mv_; }

private:
    static float CompensateVoltage(uint16_t raw_mv, Mode mode);
    static uint8_t RoundSoc(float soc);

    bool initialized_ = false;
    float filtered_mv_ = 0.0f;
    uint8_t displayed_percent_ = 0;
    int64_t last_sample_ms_ = 0;
    int64_t last_change_ms_ = 0;
};

#endif  // ZECTRIX_BATTERY_ESTIMATOR_H_
