#ifndef NOTE4_SYS_METRICS_H_
#define NOTE4_SYS_METRICS_H_

#include <cstdint>
#include <vector>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "note4_minus_one_page.h"
#include "zectrix_board.h"

class Note4SysMetricsSampler {
public:
    // Sample live CPU%, Disk%, RAM%, and Battery status on ESP32-S3.
    // Call ONLY while Minus-One Screen is displayed (every 5s) to save power.
    Note4SysMetrics Sample(ZectrixBoard& board);

private:
    uint8_t SampleCpuPercent();
    void EnsureStaticDiskInfo();

    uint32_t prev_idle_ticks_ = 0;
    uint32_t prev_total_ticks_ = 0;
    bool cpu_primed_ = false;
    uint8_t last_cpu_percent_ = 0;
    bool static_disk_cached_ = false;
    uint32_t cached_flash_bytes_ = 16U * 1024U * 1024U;
    uint32_t cached_base_used_bytes_ = 64U * 1024U;
    std::vector<TaskStatus_t> task_buf_;
};

#endif  // NOTE4_SYS_METRICS_H_
