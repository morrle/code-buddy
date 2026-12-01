#ifndef NOTE4_SYS_METRICS_H_
#define NOTE4_SYS_METRICS_H_

#include <cstdint>

#include "note4_minus_one_page.h"
#include "zectrix_board.h"

class Note4SysMetricsSampler {
public:
    // Sample live CPU%, Disk%, RAM%, and Battery status on ESP32-S3.
    // Call ONLY while Minus-One Screen is displayed (every 5s) to save power.
    Note4SysMetrics Sample(ZectrixBoard& board);

private:
    uint8_t SampleCpuPercent();

    uint32_t prev_idle_ticks_ = 0;
    uint32_t prev_total_ticks_ = 0;
    bool cpu_primed_ = false;
    uint8_t last_cpu_percent_ = 0;
};

#endif  // NOTE4_SYS_METRICS_H_
