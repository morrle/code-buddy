#include "note4_canvas.h"

#include <algorithm>
#include <cstdlib>

#include "zectrix_ascii_font_8x16.h"

void Note4Canvas::Clear(bool white) {
    pixels_.fill(white ? 0xFF : 0x00);
}

void Note4Canvas::Pixel(int x, int y, bool black) {
    if (x < 0 || x >= kWidth || y < 0 || y >= kHeight) {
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
    if (x < 0 || x >= kWidth || y < 0 || y >= kHeight) {
        return false;
    }
    const uint8_t byte = pixels_[static_cast<size_t>(y) * kStride + x / 8];
    const uint8_t mask = static_cast<uint8_t>(1U << (7 - (x & 7)));
    return (byte & mask) == 0;
}

void Note4Canvas::HLine(int x, int y, int width, bool black) {
    if (width <= 0 || y < 0 || y >= kHeight) {
        return;
    }
    const int left = std::max(0, x);
    const int right = std::min(kWidth, x + width);
    for (int px = left; px < right; ++px) {
        Pixel(px, y, black);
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
    const int left = std::max(0, x);
    const int top = std::max(0, y);
    const int right = std::min(kWidth, x + width);
    const int bottom = std::min(kHeight, y + height);
    for (int py = top; py < bottom; ++py) {
        for (int px = left; px < right; ++px) {
            Pixel(px, py, black);
        }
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

void Note4Canvas::FillCircle(int cx, int cy, int radius, bool black) {
    if (radius < 0) {
        return;
    }
    for (int dy = -radius; dy <= radius; ++dy) {
        for (int dx = -radius; dx <= radius; ++dx) {
            if (dx * dx + dy * dy <= radius * radius) {
                Pixel(cx + dx, cy + dy, black);
            }
        }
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
        const Note4GlyphEntry* g = FindGlyph(font, cp);
        if (g == nullptr) {
            g = FindGlyph(font, '?');
        }
        width += (g != nullptr) ? g->advance : (font.line_height / 2);
        if (count > 0) {
            width += letter_spacing;
        }
        ++count;
    }
    return width;
}

void Note4Canvas::Text(int x, int y, const char* text, int scale,
                       bool inverted) {
    if (text == nullptr || scale <= 0) {
        return;
    }
    int cursor_x = x;
    for (const unsigned char* cursor =
             reinterpret_cast<const unsigned char*>(text);
         *cursor != '\0'; ++cursor) {
        unsigned char code = *cursor;
        if (code < 0x20 || code > 0x7E) {
            code = '?';
        }
        const size_t glyph_index = code - 0x20;
        const uint16_t* glyph = kZectrixAsciiFont8x16[glyph_index];
        const int glyph_width = kZectrixAsciiFontWidths[glyph_index];
        if (inverted) {
            FillRect(cursor_x, y, glyph_width * scale, 16 * scale, true);
        }
        for (int row = 0; row < 16; ++row) {
            for (int column = 0; column < glyph_width; ++column) {
                const bool set = (glyph[row] & (1U << (15 - column))) != 0;
                if (!set && !inverted) {
                    continue;
                }
                FillRect(cursor_x + column * scale, y + row * scale,
                         scale, scale, inverted ? !set : true);
            }
        }
        cursor_x += glyph_width * scale;
    }
}

void Note4Canvas::TextRight(int right_x, int y, const char* text, int scale,
                            bool inverted) {
    Text(right_x - TextWidth(text, scale), y, text, scale, inverted);
}

void Note4Canvas::TextCentered(int center_x, int y, const char* text, int scale,
                               bool inverted) {
    Text(center_x - TextWidth(text, scale) / 2, y, text, scale, inverted);
}

int Note4Canvas::TextWidth(const char* text, int scale) const {
    if (text == nullptr || scale <= 0) {
        return 0;
    }
    int width = 0;
    for (const unsigned char* cursor =
             reinterpret_cast<const unsigned char*>(text);
         *cursor != '\0'; ++cursor) {
        unsigned char code = *cursor;
        if (code < 0x20 || code > 0x7E) {
            code = '?';
        }
        width += kZectrixAsciiFontWidths[code - 0x20] * scale;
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
    for (int row = 0; row < rect.height; ++row) {
        for (int col = 0; col < rect.width; ++col) {
            if (IsBlack(rect.x + col, rect.y + row)) {
                const size_t idx = static_cast<size_t>(row) * row_bytes + (col / 8);
                (*out)[idx] &= static_cast<uint8_t>(~(1U << (7 - (col & 7))));
            }
        }
    }
}
