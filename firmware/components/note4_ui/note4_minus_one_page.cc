#include "note4_minus_one_page.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "note4_font.h"

namespace {

constexpr int kFooterTop = 274;
constexpr int kMaxVisualLines = 14;
constexpr int kStreamLineStep = 15;
constexpr int kStreamMaxWidth = 376;

// Wrap a single UTF-8 string into visual lines fitting within max_width pixels
// in O(N) time by accumulating each glyph's advance directly.
void WrapUtf8Line(const Note4Canvas& canvas, const std::string& input,
                  const Note4BitmapFont& font, int max_width,
                  std::vector<std::string>* out) {
    if (input.empty()) {
        out->push_back("");
        return;
    }

    size_t pos = 0;
    while (pos < input.size()) {
        const size_t line_start = pos;
        int line_width = 0;

        while (pos < input.size()) {
            const unsigned char c0 = static_cast<unsigned char>(input[pos]);
            size_t char_len = 1;
            uint32_t cp = '?';
            if ((c0 & 0x80U) == 0) {
                cp = c0;
            } else if ((c0 & 0xE0U) == 0xC0U && pos + 1 < input.size()) {
                char_len = 2;
                cp = ((c0 & 0x1FU) << 6) |
                     (static_cast<unsigned char>(input[pos + 1]) & 0x3FU);
            } else if ((c0 & 0xF0U) == 0xE0U && pos + 2 < input.size()) {
                char_len = 3;
                cp = ((c0 & 0x0FU) << 12) |
                     ((static_cast<unsigned char>(input[pos + 1]) & 0x3FU) << 6) |
                     (static_cast<unsigned char>(input[pos + 2]) & 0x3FU);
            } else if ((c0 & 0xF8U) == 0xF0U && pos + 3 < input.size()) {
                char_len = 4;
                cp = ((c0 & 0x07U) << 18) |
                     ((static_cast<unsigned char>(input[pos + 1]) & 0x3FU) << 12) |
                     ((static_cast<unsigned char>(input[pos + 2]) & 0x3FU) << 6) |
                     (static_cast<unsigned char>(input[pos + 3]) & 0x3FU);
            }

            const int adv = canvas.MeasureCodepoint(cp, font);
            if (line_width + adv > max_width && pos > line_start) {
                break;
            }
            line_width += adv;
            pos += char_len;
            if (line_width >= max_width) {
                break;
            }
        }
        out->push_back(input.substr(line_start, pos - line_start));
    }
}

}  // namespace

void Note4MinusOnePage::Render(Note4Canvas& canvas, const Note4Rect& rect) {
    if (stream_ != nullptr && stream_->HasActiveStream()) {
        RenderStreamMode(canvas, rect);
    } else {
        RenderMonitorMode(canvas, rect);
    }
}

void Note4MinusOnePage::DrawMetricBar(Note4Canvas& canvas, int y,
                                      const char* title, const char* detail,
                                      uint8_t percent, bool valid) {
    constexpr int kLeft = 16;
    constexpr int kRight = 384;
    constexpr int kBarW = kRight - kLeft;
    constexpr int kBarH = 14;

    // Row header: title on left, detail + bold % on right
    canvas.TextUtf8(kLeft, y, title, Note4FontZh14(), true);

    char pct_buf[12] = {};
    if (valid) {
        std::snprintf(pct_buf, sizeof(pct_buf), "%u%%",
                      static_cast<unsigned>(std::min<uint8_t>(percent, 100)));
    } else {
        std::snprintf(pct_buf, sizeof(pct_buf), "--%%");
    }
    const int pct_w = canvas.MeasureUtf8(pct_buf, Note4FontNum15());
    canvas.TextUtf8Right(kRight, y + 1, pct_buf, Note4FontNum15(), true);

    if (detail != nullptr && detail[0] != '\0') {
        canvas.TextUtf8Right(kRight - pct_w - 10, y + 2, detail,
                             Note4FontZh12(), true);
    }

    // Crisp horizontal bar gauge with 2px inner padding and subtle quarter ticks
    const int bar_y = y + 21;
    canvas.RoundRect(kLeft, bar_y, kBarW, kBarH, 3, true);

    const int inner_x = kLeft + 2;
    const int inner_y = bar_y + 2;
    const int inner_w = kBarW - 4;
    const int inner_h = kBarH - 4;

    if (valid) {
        const uint8_t clamped = std::min<uint8_t>(percent, 100);
        int fill_w = (static_cast<int>(clamped) * inner_w + 50) / 100;
        if (clamped > 0 && fill_w < 3) {
            fill_w = 3;
        }
        if (fill_w > 0) {
            canvas.FillRoundRect(inner_x, inner_y, fill_w, inner_h, 2, true);
        }
    }

    // Subtle 25% / 50% / 75% scale ticks on the unfilled track
    for (int q = 1; q <= 3; ++q) {
        const int tx = inner_x + (inner_w * q) / 4;
        if (!canvas.IsBlack(tx, inner_y + inner_h / 2)) {
            canvas.VLine(tx, bar_y + kBarH - 4, 3, true);
        }
    }
}

void Note4MinusOnePage::RenderMonitorMode(Note4Canvas& canvas,
                                          const Note4Rect& rect) {
    // Sub-header
    canvas.TextUtf8(16, rect.y + 8, "系统状态监控", Note4FontZh14(), true);
    canvas.TextUtf8Right(384, rect.y + 10, "实时终端空闲 · 5s 刷新",
                         Note4FontZh12(), true);
    canvas.HLine(16, rect.y + 29, 368, true);

    // 1. CPU
    DrawMetricBar(canvas, rect.y + 39, "CPU 占用", "ESP32-S3 双核",
                  metrics_.cpu_percent, true);

    // 2. Memory (Internal SRAM)
    char ram_detail[40] = {};
    std::snprintf(ram_detail, sizeof(ram_detail), "%lu / %lu KB",
                  static_cast<unsigned long>(metrics_.ram_used_kb),
                  static_cast<unsigned long>(metrics_.ram_total_kb));
    DrawMetricBar(canvas, rect.y + 86, "内存占用", ram_detail,
                  metrics_.ram_percent, true);

    // 3. Disk (Flash storage)
    char disk_detail[40] = {};
    std::snprintf(disk_detail, sizeof(disk_detail), "%.1f / %.1f MB",
                  static_cast<double>(metrics_.disk_used_kb) / 1024.0,
                  static_cast<double>(metrics_.disk_total_kb) / 1024.0);
    DrawMetricBar(canvas, rect.y + 133, "磁盘占用", disk_detail,
                  metrics_.disk_percent, true);

    // 4. Battery
    char bat_detail[48] = {};
    if (metrics_.battery_valid) {
        const char* state_str =
            metrics_.battery_full
                ? "已充满"
                : (metrics_.battery_charging ? "充电中" : "电池供电");
        std::snprintf(bat_detail, sizeof(bat_detail), "%umV · %s",
                      static_cast<unsigned>(metrics_.battery_mv), state_str);
    } else {
        std::snprintf(bat_detail, sizeof(bat_detail), "未检测到电池");
    }
    DrawMetricBar(canvas, rect.y + 180, "电池情况", bat_detail,
                  metrics_.battery_percent, metrics_.battery_valid);

    // Footer hint
    canvas.HLine(0, kFooterTop, Note4Canvas::kWidth, true);
    canvas.TextUtf8Centered(Note4Canvas::kWidth / 2, kFooterTop + 6,
                            "等待 CLI 文本流输入   长按下键: 返回桌面 1",
                            Note4FontZh12(), true);
}

void Note4MinusOnePage::RenderStreamMode(Note4Canvas& canvas,
                                         const Note4Rect& rect) {
    std::vector<std::string> raw_lines;
    std::string source;
    size_t total_lines = 0;
    stream_->GetTailLines(kMaxVisualLines * 2, &raw_lines, &source,
                          &total_lines);

    // Inverted terminal header strip
    canvas.FillRect(0, rect.y, Note4Canvas::kWidth, 22, true);
    char hdr_left[64] = {};
    std::snprintf(hdr_left, sizeof(hdr_left), ">_ %s",
                  source.empty() ? "CLI STREAM" : source.c_str());
    canvas.TextUtf8(12, rect.y + 4, hdr_left, Note4FontZh12(), false);

    char hdr_right[32] = {};
    std::snprintf(hdr_right, sizeof(hdr_right), "共 %u 行",
                  static_cast<unsigned>(total_lines));
    canvas.TextUtf8Right(388, rect.y + 4, hdr_right, Note4FontZh12(), false);

    // Wrap raw lines to pixel width and render latest kMaxVisualLines lines
    std::vector<std::string> wrapped;
    wrapped.reserve(raw_lines.size() + 8);
    for (const std::string& line : raw_lines) {
        WrapUtf8Line(canvas, line, Note4FontZh12(), kStreamMaxWidth, &wrapped);
    }

    const size_t start =
        wrapped.size() > static_cast<size_t>(kMaxVisualLines)
            ? wrapped.size() - static_cast<size_t>(kMaxVisualLines)
            : 0;
    int y = rect.y + 28;
    for (size_t i = start; i < wrapped.size(); ++i) {
        canvas.TextUtf8(12, y, wrapped[i].c_str(), Note4FontZh12(), true);
        y += kStreamLineStep;
    }

    // Footer hint
    canvas.HLine(0, kFooterTop, Note4Canvas::kWidth, true);
    canvas.TextUtf8Centered(Note4Canvas::kWidth / 2, kFooterTop + 6,
                            "OK: 清空流并返回监控   长按下键: 返回桌面 1",
                            Note4FontZh12(), true);
}
