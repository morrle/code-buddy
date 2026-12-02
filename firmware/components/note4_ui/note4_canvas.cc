#include "note4_canvas.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

Note4Canvas::Note4Canvas() {
#ifdef ESP_PLATFORM
    pixels_ = static_cast<uint8_t*>(heap_caps_calloc_prefer(
        ZECTRIX_EPD_1BPP_FRAME_BYTES, 1, 2,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_8BIT));
#else
    pixels_ = static_cast<uint8_t*>(
        std::calloc(ZECTRIX_EPD_1BPP_FRAME_BYTES, 1));
#endif
}

Note4Canvas::~Note4Canvas() {
    if (pixels_ != nullptr) {
#ifdef ESP_PLATFORM
        heap_caps_free(pixels_);
#else
        std::free(pixels_);
#endif
        pixels_ = nullptr;
    }
}

void Note4Canvas::Clear(bool white) {
    if (pixels_ == nullptr) return;
    std::memset(pixels_, white ? 0xFF : 0x00, ZECTRIX_EPD_1BPP_FRAME_BYTES);
}

void Note4Canvas::Pixel(int x, int y, bool black) {
    if (pixels_ == nullptr || x < 0 || x >= kWidth || y < 0 || y >= kHeight) {
        return;
    }
    uint8_t& byte = pixels_[static_cast<size_t>(y) * kStride + x / 8];
    const uint8_t mask = static_cast<uint8_t>(1U << (7 - (x & 7)));
    if (black) {
        byte &= static_cast<uint8_t>(~mask);
    } else {
        byte |= mask;
    }
}

bool Note4Canvas::IsBlack(int x, int y) const {
    if (pixels_ == nullptr || x < 0 || x >= kWidth || y < 0 || y >= kHeight) {
        return false;
    }
    const uint8_t byte = pixels_[static_cast<size_t>(y) * kStride + x / 8];
    const uint8_t mask = static_cast<uint8_t>(1U << (7 - (x & 7)));
    return (byte & mask) == 0;
}

void Note4Canvas::HLine(int x, int y, int width, bool black) {
    if (pixels_ == nullptr || width <= 0 || y < 0 || y >= kHeight) {
        return;
    }
    const int left = std::max(0, x);
    const int right = std::min(kWidth, x + width);
    if (left >= right) {
        return;
    }

    uint8_t* row = pixels_ + static_cast<size_t>(y) * kStride;
    const int first_byte = left >> 3;
    const int last_byte = (right - 1) >> 3;
    const uint8_t first_mask = static_cast<uint8_t>(0xFFU >> (left & 7));
    const int end_bits = ((right - 1) & 7) + 1;
    const uint8_t last_mask = static_cast<uint8_t>(0xFFU << (8 - end_bits));

    if (first_byte == last_byte) {
        const uint8_t mask = static_cast<uint8_t>(first_mask & last_mask);
        if (black) {
            row[first_byte] &= static_cast<uint8_t>(~mask);
        } else {
            row[first_byte] |= mask;
        }
        return;
    }

    if (black) {
        row[first_byte] &= static_cast<uint8_t>(~first_mask);
        if (last_byte - first_byte > 1) {
            std::memset(row + first_byte + 1, 0x00,
                        static_cast<size_t>(last_byte - first_byte - 1));
        }
        row[last_byte] &= static_cast<uint8_t>(~last_mask);
    } else {
        row[first_byte] |= first_mask;
        if (last_byte - first_byte > 1) {
            std::memset(row + first_byte + 1, 0xFF,
                        static_cast<size_t>(last_byte - first_byte - 1));
        }
        row[last_byte] |= last_mask;
    }
}

void Note4Canvas::VLine(int x, int y, int height, bool black) {
    if (height <= 0 || x < 0 || x >= kWidth) {
        return;
    }
    const int top = std::max(0, y);
    const int bottom = std::min(kHeight, y + height);
    for (int py = top; py < bottom; ++py) {
        Pixel(x, py, black);
    }
}

void Note4Canvas::DashedHLine(int x, int y, int width, int dash_len,
                              int gap_len, bool black) {
    if (width <= 0 || dash_len <= 0) {
        return;
    }
    const int period = dash_len + std::max(0, gap_len);
    for (int i = 0; i < width; ++i) {
        if ((i % period) < dash_len) {
            Pixel(x + i, y, black);
        }
    }
}

void Note4Canvas::DashedVLine(int x, int y, int height, int dash_len,
                              int gap_len, bool black) {
    if (height <= 0 || dash_len <= 0) {
        return;
    }
    const int period = dash_len + std::max(0, gap_len);
    for (int i = 0; i < height; ++i) {
        if ((i % period) < dash_len) {
            Pixel(x, y + i, black);
        }
    }
}

void Note4Canvas::Line(int x0, int y0, int x1, int y1, bool black) {
    const int dx = std::abs(x1 - x0);
    const int sx = x0 < x1 ? 1 : -1;
    const int dy = -std::abs(y1 - y0);
    const int sy = y0 < y1 ? 1 : -1;
    int error = dx + dy;
    while (true) {
        Pixel(x0, y0, black);
        if (x0 == x1 && y0 == y1) {
            break;
        }
        const int twice = error * 2;
        if (twice >= dy) {
            error += dy;
            x0 += sx;
        }
        if (twice <= dx) {
            error += dx;
            y0 += sy;
        }
    }
}

void Note4Canvas::Rect(int x, int y, int width, int height, bool black) {
    if (width <= 0 || height <= 0) {
        return;
    }
    HLine(x, y, width, black);
    HLine(x, y + height - 1, width, black);
    VLine(x, y, height, black);
    VLine(x + width - 1, y, height, black);
}

void Note4Canvas::FillRect(int x, int y, int width, int height, bool black) {
    if (width <= 0 || height <= 0) {
        return;
    }
    const int top = std::max(0, y);
    const int bottom = std::min(kHeight, y + height);
    for (int py = top; py < bottom; ++py) {
        HLine(x, py, width, black);
    }
}

void Note4Canvas::RoundRect(int x, int y, int width, int height, int radius,
                            bool black) {
    if (width <= 0 || height <= 0) {
        return;
    }
    const int r = std::max(0, std::min({radius, width / 2, height / 2}));
    if (r == 0) {
        Rect(x, y, width, height, black);
        return;
    }
    HLine(x + r, y, width - 2 * r, black);
    HLine(x + r, y + height - 1, width - 2 * r, black);
    VLine(x, y + r, height - 2 * r, black);
    VLine(x + width - 1, y + r, height - 2 * r, black);

    int f = 1 - r;
    int ddF_x = 1;
    int ddF_y = -2 * r;
    int cx = 0;
    int cy = r;
    const int x0 = x + r;
    const int x1 = x + width - 1 - r;
    const int y0 = y + r;
    const int y1 = y + height - 1 - r;

    while (cx <= cy) {
        Pixel(x0 - cx, y0 - cy, black);
        Pixel(x0 - cy, y0 - cx, black);
        Pixel(x1 + cx, y0 - cy, black);
        Pixel(x1 + cy, y0 - cx, black);
        Pixel(x0 - cx, y1 + cy, black);
        Pixel(x0 - cy, y1 + cx, black);
        Pixel(x1 + cx, y1 + cy, black);
        Pixel(x1 + cy, y1 + cx, black);

        if (f >= 0) {
            --cy;
            ddF_y += 2;
            f += ddF_y;
        }
        ++cx;
        ddF_x += 2;
        f += ddF_x;
    }
}

void Note4Canvas::FillRoundRect(int x, int y, int width, int height, int radius,
                                bool black) {
    if (width <= 0 || height <= 0) {
        return;
    }
    const int r = std::max(0, std::min({radius, width / 2, height / 2}));
    if (r == 0) {
        FillRect(x, y, width, height, black);
        return;
    }
    FillRect(x, y + r, width, height - 2 * r, black);

    int f = 1 - r;
    int ddF_x = 1;
    int ddF_y = -2 * r;
    int cx = 0;
    int cy = r;
    const int x0 = x + r;
    const int x1 = x + width - 1 - r;
    const int y0 = y + r;
    const int y1 = y + height - 1 - r;

    while (cx <= cy) {
        HLine(x0 - cx, y0 - cy, (x1 + cx) - (x0 - cx) + 1, black);
        HLine(x0 - cy, y0 - cx, (x1 + cy) - (x0 - cy) + 1, black);
        HLine(x0 - cx, y1 + cy, (x1 + cx) - (x0 - cx) + 1, black);
        HLine(x0 - cy, y1 + cx, (x1 + cy) - (x0 - cy) + 1, black);
        if (f >= 0) {
            --cy;
            ddF_y += 2;
            f += ddF_y;
        }
        ++cx;
        ddF_x += 2;
        f += ddF_x;
    }
}

void Note4Canvas::Circle(int cx, int cy, int radius, bool black) {
    if (radius < 0) {
        return;
    }
    int f = 1 - radius;
    int ddF_x = 1;
    int ddF_y = -2 * radius;
    int x = 0;
    int y = radius;
    while (x <= y) {
        Pixel(cx + x, cy + y, black);
        Pixel(cx - x, cy + y, black);
        Pixel(cx + x, cy - y, black);
        Pixel(cx - x, cy - y, black);
        Pixel(cx + y, cy + x, black);
        Pixel(cx - y, cy + x, black);
        Pixel(cx + y, cy - x, black);
        Pixel(cx - y, cy - x, black);
        if (f >= 0) {
            --y;
            ddF_y += 2;
            f += ddF_y;
        }
        ++x;
        ddF_x += 2;
        f += ddF_x;
    }
}

void Note4Canvas::DrawMask32(int x, int y, int width, int height,
                             const uint32_t* rows, bool black) {
    if (rows == nullptr || width <= 0 || width > 32 || height <= 0) {
        return;
    }
    for (int row = 0; row < height; ++row) {
        const uint32_t bits = rows[row];
        for (int col = 0; col < width; ++col) {
            if ((bits & (1UL << (width - 1 - col))) != 0) {
                Pixel(x + col, y + row, black);
            }
        }
    }
}

void Note4Canvas::DrawBitmap1bpp(int x, int y, int width, int height,
                                 const uint8_t* data, bool black) {
    if (data == nullptr || width <= 0 || height <= 0) {
        return;
    }
    const int stride = (width + 7) / 8;
    for (int row = 0; row < height; ++row) {
        const uint8_t* row_ptr = data + static_cast<size_t>(row) * stride;
        for (int col = 0; col < width; ++col) {
            if ((row_ptr[col / 8] & (0x80U >> (col & 7))) != 0) {
                Pixel(x + col, y + row, black);
            }
        }
    }
}

namespace {

uint32_t NextUtf8Codepoint(const char** cursor) {
    const unsigned char* s = reinterpret_cast<const unsigned char*>(*cursor);
    if (*s == 0) {
        return 0;
    }
    if ((s[0] & 0x80U) == 0) {
        *cursor += 1;
        return s[0];
    }
    if ((s[0] & 0xE0U) == 0xC0U && s[1] != 0) {
        const uint32_t cp = ((s[0] & 0x1FU) << 6) | (s[1] & 0x3FU);
        *cursor += 2;
        return cp;
    }
    if ((s[0] & 0xF0U) == 0xE0U && s[1] != 0 && s[2] != 0) {
        const uint32_t cp = ((s[0] & 0x0FU) << 12) |
                            ((s[1] & 0x3FU) << 6) |
                            (s[2] & 0x3FU);
        *cursor += 3;
        return cp;
    }
    if ((s[0] & 0xF8U) == 0xF0U && s[1] != 0 && s[2] != 0 && s[3] != 0) {
        const uint32_t cp = ((s[0] & 0x07U) << 18) |
                            ((s[1] & 0x3FU) << 12) |
                            ((s[2] & 0x3FU) << 6) |
                            (s[3] & 0x3FU);
        *cursor += 4;
        return cp;
    }
    *cursor += 1;
    return '?';
}

const Note4GlyphEntry* FindGlyph(const Note4BitmapFont& font, uint32_t cp) {
    if (font.entries == nullptr || font.glyph_count == 0 || cp > 0xFFFFU) {
        return nullptr;
    }
    uint32_t lo = 0;
    uint32_t hi = font.glyph_count;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        const uint16_t mid_cp = font.entries[mid].codepoint;
        if (mid_cp == cp) {
            return &font.entries[mid];
        }
        if (mid_cp < cp) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return nullptr;
}

}  // namespace

void Note4Canvas::TextUtf8(int x, int y, const char* utf8,
                           const Note4BitmapFont& font, bool black,
                           int letter_spacing) {
    if (utf8 == nullptr) {
        return;
    }
    int cursor_x = x;
    const char* p = utf8;
    while (*p != '\0') {
        const uint32_t cp = NextUtf8Codepoint(&p);
        const Note4GlyphEntry* g = FindGlyph(font, cp);
        if (g == nullptr) {
            g = FindGlyph(font, '?');
        }
        if (g == nullptr) {
            cursor_x += font.line_height / 2 + letter_spacing;
            continue;
        }
        if (g->width > 0 && g->height > 0) {
            DrawBitmap1bpp(cursor_x + g->x_offset, y + g->y_offset,
                           g->width, g->height, font.bitmaps + g->offset,
                           black);
            if (global_bold_ && font.line_height <= 20) {
                // Crisp 1px horizontal faux-bold for UI/Chinese fonts when enabled.
                DrawBitmap1bpp(cursor_x + g->x_offset + 1, y + g->y_offset,
                               g->width, g->height, font.bitmaps + g->offset,
                               black);
            }
        }
        cursor_x += g->advance + letter_spacing;
    }
}

void Note4Canvas::TextUtf8Right(int right_x, int y, const char* utf8,
                                const Note4BitmapFont& font, bool black,
                                int letter_spacing) {
    TextUtf8(right_x - MeasureUtf8(utf8, font, letter_spacing), y, utf8, font,
             black, letter_spacing);
}

void Note4Canvas::TextUtf8Centered(int center_x, int y, const char* utf8,
                                   const Note4BitmapFont& font, bool black,
                                   int letter_spacing) {
    TextUtf8(center_x - MeasureUtf8(utf8, font, letter_spacing) / 2, y, utf8,
             font, black, letter_spacing);
}

int Note4Canvas::MeasureCodepoint(uint32_t codepoint,
                                  const Note4BitmapFont& font) const {
    const Note4GlyphEntry* g = FindGlyph(font, codepoint);
    if (g == nullptr) {
        g = FindGlyph(font, '?');
    }
    return (g != nullptr) ? g->advance : (font.line_height / 2);
}

int Note4Canvas::MeasureUtf8(const char* utf8, const Note4BitmapFont& font,
                             int letter_spacing) const {
    if (utf8 == nullptr) {
        return 0;
    }
    int width = 0;
    int count = 0;
    const char* p = utf8;
    while (*p != '\0') {
        const uint32_t cp = NextUtf8Codepoint(&p);
        width += MeasureCodepoint(cp, font);
        if (count > 0) {
            width += letter_spacing;
        }
        ++count;
    }
    return width;
}

void Note4Canvas::ExtractSubRect(const Note4Rect& rect,
                                 std::vector<uint8_t>* out) const {
    if (out == nullptr || rect.width <= 0 || rect.height <= 0) {
        return;
    }
    const int row_bytes = (rect.width + 7) / 8;
    out->assign(static_cast<size_t>(row_bytes) * rect.height, 0xFF);

    // Fast path for byte-aligned horizontal rects wholly inside canvas bounds.
    if (rect.x >= 0 && rect.y >= 0 && (rect.x & 7) == 0 &&
        rect.x + rect.width <= kWidth && rect.y + rect.height <= kHeight) {
        const int src_col_byte = rect.x >> 3;
        const int rem_bits = rect.width & 7;
        const uint8_t tail_pad =
            rem_bits == 0 ? 0x00 : static_cast<uint8_t>(0xFFU >> rem_bits);
        for (int row = 0; row < rect.height; ++row) {
            if (pixels_ == nullptr) return;
            const uint8_t* src = pixels_ +
                                 static_cast<size_t>(rect.y + row) * kStride +
                                 src_col_byte;
            uint8_t* dst = out->data() + static_cast<size_t>(row) * row_bytes;
            std::memcpy(dst, src, static_cast<size_t>(row_bytes));
            if (rem_bits != 0) {
                dst[row_bytes - 1] |= tail_pad;
            }
        }
        return;
    }

    for (int row = 0; row < rect.height; ++row) {
        for (int col = 0; col < rect.width; ++col) {
            if (IsBlack(rect.x + col, rect.y + row)) {
                const size_t idx = static_cast<size_t>(row) * row_bytes + (col / 8);
                (*out)[idx] &= static_cast<uint8_t>(~(1U << (7 - (col & 7))));
            }
        }
    }
}
