#ifndef NOTE4_CANVAS_H_
#define NOTE4_CANVAS_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "note4_font.h"
#include "zectrix_epd.h"

struct Note4Rect {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

class Note4Canvas {
public:
    static constexpr int kWidth = ZECTRIX_EPD_PANEL_WIDTH;
    static constexpr int kHeight = ZECTRIX_EPD_PANEL_HEIGHT;
    static constexpr int kStride = kWidth / 8;

    void Clear(bool white = true);
    void SetGlobalBold(bool enabled) { global_bold_ = enabled; }
    bool GlobalBold() const { return global_bold_; }
    void Pixel(int x, int y, bool black);
    bool IsBlack(int x, int y) const;

    void HLine(int x, int y, int width, bool black = true);
    void VLine(int x, int y, int height, bool black = true);
    void Line(int x0, int y0, int x1, int y1, bool black = true);
    void DashedHLine(int x, int y, int width, int dash_len = 2, int gap_len = 2,
                     bool black = true);
    void DashedVLine(int x, int y, int height, int dash_len = 2, int gap_len = 2,
                     bool black = true);

    void Rect(int x, int y, int width, int height, bool black = true);
    void FillRect(int x, int y, int width, int height, bool black = true);
    void RoundRect(int x, int y, int width, int height, int radius,
                   bool black = true);
    void FillRoundRect(int x, int y, int width, int height, int radius,
                       bool black = true);
    void Circle(int cx, int cy, int radius, bool black = true);
    void FillCircle(int cx, int cy, int radius, bool black = true);

    // Draw a 1bpp bitmap stored as one uint32_t per row, where bit (width-1-col)
    // corresponds to pixel (x + col).
    void DrawMask32(int x, int y, int width, int height, const uint32_t* rows,
                    bool black = true);

    // Draw a packed MSB-first 1bpp byte bitmap (stride = (width + 7) / 8).
    void DrawBitmap1bpp(int x, int y, int width, int height,
                        const uint8_t* data, bool black = true);

    // UTF-8 bitmap font rendering (supports ASCII + Chinese via Note4BitmapFont).
    void TextUtf8(int x, int y, const char* utf8, const Note4BitmapFont& font,
                  bool black = true, int letter_spacing = 0);
    void TextUtf8Right(int right_x, int y, const char* utf8,
                       const Note4BitmapFont& font, bool black = true,
                       int letter_spacing = 0);
    void TextUtf8Centered(int center_x, int y, const char* utf8,
                          const Note4BitmapFont& font, bool black = true,
                          int letter_spacing = 0);
    int MeasureUtf8(const char* utf8, const Note4BitmapFont& font,
                    int letter_spacing = 0) const;

    void Text(int x, int y, const char* text, int scale = 1,
              bool inverted = false);
    void TextRight(int right_x, int y, const char* text, int scale = 1,
                   bool inverted = false);
    void TextCentered(int center_x, int y, const char* text, int scale = 1,
                      bool inverted = false);
    int TextWidth(const char* text, int scale = 1) const;

    // Pack a rectangular region into a tightly packed MSB-first 1bpp buffer
    // suitable for zectrix_epd_refresh_partial_1bpp().
    void ExtractSubRect(const Note4Rect& rect, std::vector<uint8_t>* out) const;

    uint8_t* data() { return pixels_.data(); }
    const uint8_t* data() const { return pixels_.data(); }
    size_t size() const { return pixels_.size(); }

private:
    std::array<uint8_t, ZECTRIX_EPD_1BPP_FRAME_BYTES> pixels_ = {};
    bool global_bold_ = false;
};

#endif  // NOTE4_CANVAS_H_
