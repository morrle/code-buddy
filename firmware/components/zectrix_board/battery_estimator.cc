#include "battery_estimator.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace {

struct VoltageSocPoint {
    float mv;
    float soc;
};

// Standard 1S 3.7V/4.2V Li-Po OCV discharge curve under light MCU load.
// - Top endpoint 4180 mV = 100% accounts for post-charge relaxation and ±1%
//   charger termination / resistor-divider tolerance.
// - Bottom endpoint 3300 mV = 0% aligns with kLowBatteryShutdownMv.
constexpr VoltageSocPoint kSocTable[] = {
    {3300.0f,   0.0f},
    {3400.0f,   2.0f},
    {3500.0f,   5.0f},
    {3580.0f,  10.0f},
    {3620.0f,  15.0f},
    {3650.0f,  20.0f},
    {3675.0f,  25.0f},
    {3695.0f,  30.0f},
    {3715.0f,  35.0f},
    {3735.0f,  40.0f},
    {3755.0f,  45.0f},
    {3775.0f,  50.0f},
    {3795.0f,  55.0f},
    {3820.0f,  60.0f},
    {3850.0f,  65.0f},
    {3890.0f,  70.0f},
    {3930.0f,  75.0f},
    {3980.0f,  80.0f},
    {4030.0f,  85.0f},
    {4080.0f,  90.0f},
    {4130.0f,  95.0f},
    {4180.0f, 100.0f},
};

constexpr size_t kSocTableSize = sizeof(kSocTable) / sizeof(kSocTable[0]);

// Approximate IR voltage rise during charging so plugging/unplugging USB does
// not cause an abrupt SOC jump.
constexpr float kChargingCcOffsetMv = 65.0f;
constexpr float kChargingCvOffsetMv = 25.0f;
constexpr float kFullRestMv = 4180.0f;
constexpr float kEmptyCutoffMv = 3300.0f;

// Time-aware EMA smoothing constants (milliseconds).
// Discharging downward uses a slower time constant and tighter per-sample alpha
// cap to reject transient Wi-Fi TX / EPD refresh load sags, while upward
// recovery is slightly faster so filtered_mv_ rebounds cleanly after load ends
// (without ever letting displayed_percent_ jump upward).
constexpr float kDischargeDownTauMs = 45000.0f;
constexpr float kDischargeUpTauMs = 25000.0f;
constexpr float kChargeTauMs = 30000.0f;

constexpr float kMaxAlphaDischargeDown = 0.30f;
constexpr float kMaxAlphaDischargeDownLongGap = 0.50f;
constexpr float kMaxAlphaDischargeUp = 0.40f;
constexpr float kMaxAlphaCharge = 0.40f;
constexpr int64_t kLongGapMs = 180000;  // 3 minutes

// Hysteresis margin (on top of the 0.5% half-step rounding boundary):
// - Discharging from P -> P-1 requires target_soc <= P - 0.9%
// - Charging    from P -> P+1 requires target_soc >= P + 0.9%
// Keeps 0% reachable at <= 0.1% and 99% reachable at >= 98.9%.
constexpr float kStepThresholdMarginPct = 0.9f;

// Minimum dwell time between 1% display transitions.
constexpr int64_t kDischargeStepIntervalMs = 30000;     // 30s normal range
constexpr int64_t kLowBatteryStepIntervalMs = 10000;    // 10s when <= 10%
constexpr int64_t kChargeStepIntervalMs = 20000;        // 20s while charging
constexpr uint8_t kLowBatteryThresholdPct = 10;

float ComputeAlpha(int64_t dt_ms, float tau_ms, float max_alpha) {
    if (dt_ms <= 0) {
        return 0.0f;
    }
    const float dt = static_cast<float>(dt_ms);
    const float alpha = dt / (dt + tau_ms);
    return std::min(alpha, max_alpha);
}

}  // namespace

void BatteryEstimator::Reset() {
    initialized_ = false;
    filtered_mv_ = 0.0f;
    displayed_percent_ = 0;
    last_sample_ms_ = 0;
    last_change_ms_ = 0;
}

float BatteryEstimator::VoltageToSoc(float mv) {
    if (mv <= kSocTable[0].mv) {
        return 0.0f;
    }
    if (mv >= kSocTable[kSocTableSize - 1].mv) {
        return 100.0f;
    }
    for (size_t i = 1; i < kSocTableSize; ++i) {
        if (mv <= kSocTable[i].mv) {
            const float v0 = kSocTable[i - 1].mv;
            const float v1 = kSocTable[i].mv;
            const float s0 = kSocTable[i - 1].soc;
            const float s1 = kSocTable[i].soc;
            const float ratio = (mv - v0) / (v1 - v0);
            return s0 + ratio * (s1 - s0);
        }
    }
    return 100.0f;
}

float BatteryEstimator::CompensateVoltage(uint16_t raw_mv, Mode mode) {
    const float mv = static_cast<float>(raw_mv);
    switch (mode) {
        case Mode::kChargingCc:
            return std::max(0.0f, mv - kChargingCcOffsetMv);
        case Mode::kChargingCv:
            return std::max(0.0f, mv - kChargingCvOffsetMv);
        case Mode::kFull:
            return std::max(mv, kFullRestMv);
        case Mode::kDischarging:
        case Mode::kInvalid:
            return mv;
    }
    return mv;
}

uint8_t BatteryEstimator::RoundSoc(float soc) {
    const float clamped = std::clamp(soc, 0.0f, 100.0f);
    return static_cast<uint8_t>(std::lround(clamped));
}

uint8_t BatteryEstimator::Update(int64_t now_ms, uint16_t raw_mv, bool valid,
                                 Mode mode) {
    if (mode == Mode::kInvalid) {
        Reset();
        return 0;
    }

    if (!valid || raw_mv == 0) {
        return initialized_ ? displayed_percent_ : 0;
    }

    const float compensated_mv = CompensateVoltage(raw_mv, mode);

    if (!initialized_) {
        filtered_mv_ = compensated_mv;
        if (mode == Mode::kFull) {
            displayed_percent_ = 100;
        } else {
            uint8_t init_pct = RoundSoc(VoltageToSoc(filtered_mv_));
            if ((mode == Mode::kChargingCc || mode == Mode::kChargingCv) &&
                init_pct == 100) {
                init_pct = 99;
            }
            displayed_percent_ = init_pct;
        }
        last_sample_ms_ = now_ms;
        last_change_ms_ = now_ms;
        initialized_ = true;
        return displayed_percent_;
    }

    const int64_t dt_ms =
        (now_ms > last_sample_ms_) ? (now_ms - last_sample_ms_) : 0;
    const int64_t since_change_ms =
        (now_ms > last_change_ms_) ? (now_ms - last_change_ms_) : 0;
    last_sample_ms_ = now_ms;

    if (mode == Mode::kFull) {
        const float alpha = ComputeAlpha(dt_ms, kChargeTauMs, kMaxAlphaCharge);
        filtered_mv_ += alpha * (compensated_mv - filtered_mv_);
        if (filtered_mv_ < kFullRestMv) {
            filtered_mv_ = kFullRestMv;
        }
        if (displayed_percent_ != 100) {
            displayed_percent_ = 100;
            last_change_ms_ = now_ms;
        }
        return displayed_percent_;
    }

    if (mode == Mode::kChargingCc || mode == Mode::kChargingCv) {
        const float alpha = ComputeAlpha(dt_ms, kChargeTauMs, kMaxAlphaCharge);
        filtered_mv_ += alpha * (compensated_mv - filtered_mv_);

        // Strictly monotonic non-decreasing while charging, capped at 99% until
        // the charger reports full (unless already at 100%).
        if (displayed_percent_ < 99) {
            const float target_soc = VoltageToSoc(filtered_mv_);
            const float rise_threshold =
                static_cast<float>(displayed_percent_) + kStepThresholdMarginPct;
            if (target_soc >= rise_threshold &&
                since_change_ms >= kChargeStepIntervalMs) {
                const uint8_t target_cap =
                    std::min<uint8_t>(99, RoundSoc(target_soc));
                const int64_t allowed_steps = std::clamp<int64_t>(
                    since_change_ms / kChargeStepIntervalMs, 1, 3);
                const uint8_t step = static_cast<uint8_t>(std::min<int64_t>(
                    allowed_steps,
                    static_cast<int64_t>(target_cap - displayed_percent_)));
                if (step > 0) {
                    displayed_percent_ =
                        static_cast<uint8_t>(displayed_percent_ + step);
                    last_change_ms_ = now_ms;
                }
            }
        }
        return displayed_percent_;
    }

    // Discharging mode: asymmetric EMA keeps filtered_mv_ immune to short load
    // sags while still recovering cleanly when the load ends.
    if (compensated_mv < filtered_mv_) {
        const float max_alpha = (dt_ms >= kLongGapMs)
                                    ? kMaxAlphaDischargeDownLongGap
                                    : kMaxAlphaDischargeDown;
        const float alpha =
            ComputeAlpha(dt_ms, kDischargeDownTauMs, max_alpha);
        filtered_mv_ += alpha * (compensated_mv - filtered_mv_);
    } else if (compensated_mv > filtered_mv_) {
        const float alpha =
            ComputeAlpha(dt_ms, kDischargeUpTauMs, kMaxAlphaDischargeUp);
        filtered_mv_ += alpha * (compensated_mv - filtered_mv_);
    }

    // Emergency cutoff: immediately report 0% if both raw and filtered voltage
    // have reached the shutdown threshold.
    if (raw_mv <= static_cast<uint16_t>(kEmptyCutoffMv) &&
        filtered_mv_ <= kEmptyCutoffMv) {
        if (displayed_percent_ != 0) {
            displayed_percent_ = 0;
            last_change_ms_ = now_ms;
        }
        return displayed_percent_;
    }

    // Strictly monotonic non-increasing while discharging: displayed_percent_
    // can never increase without charging.
    if (displayed_percent_ > 0) {
        const float target_soc = VoltageToSoc(filtered_mv_);
        const float drop_threshold =
            static_cast<float>(displayed_percent_) - kStepThresholdMarginPct;
        const int64_t step_interval =
            (displayed_percent_ <= kLowBatteryThresholdPct)
                ? kLowBatteryStepIntervalMs
                : kDischargeStepIntervalMs;

        if (target_soc <= drop_threshold && since_change_ms >= step_interval) {
            const uint8_t target_floor = RoundSoc(target_soc);
            const uint8_t gap =
                (displayed_percent_ > target_floor)
                    ? static_cast<uint8_t>(displayed_percent_ - target_floor)
                    : 1U;
            // Limit each poll to at most 1% under normal polling so a single
            // load-sag sample cannot ratchet the display down; allow up to 2%
            // after long polling gaps (>3 min) or in the steep low-battery knee.
            const uint8_t max_step =
                (dt_ms >= kLongGapMs ||
                 displayed_percent_ <= kLowBatteryThresholdPct)
                    ? 2U
                    : 1U;
            const uint8_t step = std::min(gap, max_step);
            displayed_percent_ =
                static_cast<uint8_t>(displayed_percent_ - step);
            last_change_ms_ = now_ms;
        }
    }

    return displayed_percent_;
}
