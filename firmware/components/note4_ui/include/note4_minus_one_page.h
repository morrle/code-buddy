#ifndef NOTE4_MINUS_ONE_PAGE_H_
#define NOTE4_MINUS_ONE_PAGE_H_

#include <cstdint>

#include "note4_page.h"
#include "note4_text_stream.h"

struct Note4SysMetrics {
    uint8_t cpu_percent = 0;
    uint8_t ram_percent = 0;
    uint32_t ram_used_kb = 0;
    uint32_t ram_total_kb = 0;
    uint8_t disk_percent = 0;
    uint32_t disk_used_kb = 0;
    uint32_t disk_total_kb = 0;
    bool battery_valid = false;
    uint8_t battery_percent = 0;
    uint16_t battery_mv = 0;
    bool battery_charging = false;
    bool battery_full = false;
};

// Permanent system Minus-One Screen (non-replaceable by CLI desktop slots).
// - Idle mode (no active CLI stream): horizontal bar gauges for CPU, RAM, Disk, Battery.
// - Live stream mode (when CLI pushes valid UTF-8 text): real-time text terminal.
class Note4MinusOnePage : public Note4Page {
public:
    explicit Note4MinusOnePage(Note4TextStream* stream = nullptr)
        : stream_(stream) {}

    void SetStream(Note4TextStream* stream) { stream_ = stream; }
    void SetMetrics(const Note4SysMetrics& metrics) { metrics_ = metrics; }
    const Note4SysMetrics& metrics() const { return metrics_; }

    const char* id() const override { return "system_minus_one"; }
    const char* status_label() const override {
        return (stream_ != nullptr && stream_->HasActiveStream())
                   ? "负一屏 · 终端"
                   : "负一屏";
    }

    void Render(Note4Canvas& canvas, const Note4Rect& rect) override;

private:
    void RenderMonitorMode(Note4Canvas& canvas, const Note4Rect& rect);
    void RenderStreamMode(Note4Canvas& canvas, const Note4Rect& rect);
    void DrawMetricBar(Note4Canvas& canvas, int y, const char* title,
                       const char* detail, uint8_t percent,
                       bool valid = true);

    Note4TextStream* stream_ = nullptr;
    Note4SysMetrics metrics_ = {};
};

#endif  // NOTE4_MINUS_ONE_PAGE_H_
