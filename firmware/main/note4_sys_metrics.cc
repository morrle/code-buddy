#include "note4_sys_metrics.h"

#include <algorithm>
#include <cstring>
#include <vector>

#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_image_format.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

uint8_t Note4SysMetricsSampler::SampleCpuPercent() {
#if configGENERATE_RUN_TIME_STATS
    const UBaseType_t task_count = uxTaskGetNumberOfTasks();
    std::vector<TaskStatus_t> tasks(task_count + 4);
    uint32_t total_runtime = 0;
    const UBaseType_t populated =
        uxTaskGetSystemState(tasks.data(), tasks.size(), &total_runtime);

    uint32_t idle_runtime = 0;
    for (UBaseType_t i = 0; i < populated; ++i) {
        if (tasks[i].pcTaskName != nullptr &&
            std::strncmp(tasks[i].pcTaskName, "IDLE", 4) == 0) {
            idle_runtime += tasks[i].ulRunTimeCounter;
        }
    }

    // Dual-core ESP32-S3 has 2 idle tasks, so total CPU capacity is 2x total_runtime.
    const uint32_t scaled_total = total_runtime * portNUM_PROCESSORS;
    if (cpu_primed_) {
        const uint32_t d_total = scaled_total - prev_total_ticks_;
        const uint32_t d_idle = idle_runtime - prev_idle_ticks_;
        if (d_total > 0) {
            const uint32_t busy = (d_total > d_idle) ? (d_total - d_idle) : 0;
            const uint32_t pct = (busy * 100U + d_total / 2U) / d_total;
            last_cpu_percent_ = static_cast<uint8_t>(std::min<uint32_t>(pct, 100U));
        }
    }
    prev_idle_ticks_ = idle_runtime;
    prev_total_ticks_ = scaled_total;
    cpu_primed_ = true;
    return last_cpu_percent_;
#else
    return 0;
#endif
}

Note4SysMetrics Note4SysMetricsSampler::Sample(ZectrixBoard& board) {
    Note4SysMetrics m;

    // 1. CPU utilization (%)
    m.cpu_percent = SampleCpuPercent();

    // 2. Internal SRAM utilization (meaningful live RAM pressure on ESP32-S3)
    const size_t sram_total =
        heap_caps_get_total_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const size_t sram_free =
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const size_t sram_used = (sram_total > sram_free) ? (sram_total - sram_free) : 0;
    m.ram_total_kb = static_cast<uint32_t>(sram_total / 1024);
    m.ram_used_kb = static_cast<uint32_t>(sram_used / 1024);
    m.ram_percent =
        sram_total > 0
            ? static_cast<uint8_t>(std::min<size_t>(100, (sram_used * 100) / sram_total))
            : 0;

    // 3. Disk / Flash utilization (bootloader + running app binary + NVS vs 16MB Flash)
    uint32_t flash_bytes = 16U * 1024U * 1024U;
    esp_flash_get_size(nullptr, &flash_bytes);
    uint32_t used_bytes = 64U * 1024U;  // Bootloader + partition table + otadata

    const esp_partition_t* running = esp_ota_get_running_partition();
    if (running != nullptr) {
        const esp_partition_pos_t pos = {
            .offset = running->address,
            .size = running->size,
        };
        esp_image_metadata_t meta = {};
        if (esp_image_get_metadata(&pos, &meta) == ESP_OK) {
            used_bytes += meta.image_len;
        }
    }
    nvs_stats_t nvs_stats = {};
    if (nvs_get_stats(nullptr, &nvs_stats) == ESP_OK) {
        used_bytes += static_cast<uint32_t>(nvs_stats.used_entries) * 32U;
    }

    m.disk_total_kb = flash_bytes / 1024U;
    m.disk_used_kb = std::min(used_bytes / 1024U, m.disk_total_kb);
    m.disk_percent =
        m.disk_total_kb > 0
            ? static_cast<uint8_t>(
                  std::min<uint32_t>(100U, (m.disk_used_kb * 100U) / m.disk_total_kb))
            : 0;

    // 4. Battery snapshot
    const ZectrixPowerSnapshot power = board.ReadPowerSnapshot();
    m.battery_valid = power.battery_valid;
    m.battery_percent = power.charge.full ? 100 : power.battery_percent;
    m.battery_mv = power.battery_mv;
    m.battery_charging = power.charge.charging;
    m.battery_full = power.charge.full;
    return m;
}
